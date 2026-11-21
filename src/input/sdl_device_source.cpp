#include <SDL3/SDL.h>

#include "bridge.h"
#include "sdl_controller.h"

#include <utility>

// ---------------------------------------------------------------------------
// The one file in the input chain that talks to SDL.
//
// Everything here is a thin adapter: SDL's state in, a Device out, and a Device
// fed to the pure `translate`. The reasoning about what those numbers mean lives
// in sdl_controller.cpp, where it can be tested without a controller attached,
// which is why SDL is not included there.
// ---------------------------------------------------------------------------

namespace cellforge::input::sdl {

namespace {

// SDL's basis is 0..65535 and the pad model's is 0..255, and the reference
// bridges them with a multiply by 257 (sdl_pad_handler.cpp:862-863).
constexpr std::uint8_t kRumbleScale = 257;

class SdlDeviceSource final : public DeviceSource {
public:
    explicit SdlDeviceSource(std::int64_t instance_id)
    {
        gamepad_ = SDL_OpenGamepad(static_cast<SDL_JoystickID>(instance_id));
        if (!gamepad_)
            return;

        if (const char* name = SDL_GetGamepadName(gamepad_))
            name_ = name;
        else
            name_ = "Game controller";

        // A sensor only counts if it can also be *switched on*. The reference asks
        // and then enables, and a sensor it cannot enable is reported as absent
        // (sdl_pad_handler.cpp:261-262 and :290-309): a controller that advertises
        // a gyro it will not produce is worse than one that admits it has none.
        if (SDL_GamepadHasSensor(gamepad_, SDL_SENSOR_ACCEL) &&
            SDL_SetGamepadSensorEnabled(gamepad_, SDL_SENSOR_ACCEL, true))
            has_accel_ = true;
        if (SDL_GamepadHasSensor(gamepad_, SDL_SENSOR_GYRO) &&
            SDL_SetGamepadSensorEnabled(gamepad_, SDL_SENSOR_GYRO, true))
            has_gyro_ = true;

        // Only the left/right motors count, and deliberately not the triggers. The
        // reference asks for trigger rumble and then never sends it, because the
        // implementation is wrong and the effect is unpleasant
        // (sdl_pad_handler.cpp:868-871). Claiming motors we will not drive would
        // tell a game to wait for vibration that never arrives.
        const SDL_PropertiesID props = SDL_GetGamepadProperties(gamepad_);
        has_rumble_ = SDL_GetBooleanProperty(props, SDL_PROP_GAMEPAD_CAP_RUMBLE_BOOLEAN, false);
    }

    ~SdlDeviceSource() override
    {
        if (gamepad_)
            SDL_CloseGamepad(gamepad_);
    }

    bool available() const override { return gamepad_ != nullptr; }
    std::string name() const override { return name_; }
    std::uint16_t vendor_id() const override
    {
        return gamepad_ ? static_cast<std::uint16_t>(SDL_GetGamepadVendor(gamepad_)) : 0;
    }
    std::uint16_t product_id() const override
    {
        return gamepad_ ? static_cast<std::uint16_t>(SDL_GetGamepadProduct(gamepad_)) : 0;
    }
    bool has_accel() const override { return has_accel_; }
    bool has_gyro() const override { return has_gyro_; }
    bool has_rumble() const override { return has_rumble_; }

    bool read(Device& out) override
    {
        if (!gamepad_)
            return false;

        out = Device{};
        for (std::size_t i = 0; i < kSdlButtonCount; i++)
        {
            out.buttons[i] =
                SDL_GetGamepadButton(gamepad_, static_cast<SDL_GamepadButton>(i)) != 0;
        }
        for (std::size_t i = 0; i < kSdlAxisCount; i++)
        {
            out.axes[i] = SDL_GetGamepadAxis(gamepad_, static_cast<SDL_GamepadAxis>(i));
        }

        // Already enabled in the constructor and left on for the life of the
        // handle, so a read is just a read. A sensor that stops producing leaves
        // `has_accel` false for this sample rather than reporting a stale zero.
        if (has_accel_)
        {
            float values[3] = {0.0f, 0.0f, 0.0f};
            if (SDL_GetGamepadSensorData(gamepad_, SDL_SENSOR_ACCEL, values, 3))
            {
                out.has_accel = true;
                out.accel = {values[0], values[1], values[2]};
            }
        }
        if (has_gyro_)
        {
            float values[3] = {0.0f, 0.0f, 0.0f};
            if (SDL_GetGamepadSensorData(gamepad_, SDL_SENSOR_GYRO, values, 3))
            {
                out.has_gyro = true;
                out.gyro = {values[0], values[1], values[2]};
            }
        }
        return true;
    }

    bool rumble(std::uint8_t lowfreq, std::uint8_t highfreq) override
    {
        if (!gamepad_ || !has_rumble_)
            return false;
        // Low frequency first: the left motor is the heavy one
        // (sdl_pad_handler.cpp:862-863), and the arguments are in that order.
        return SDL_RumbleGamepad(gamepad_, static_cast<std::uint16_t>(lowfreq * kRumbleScale),
                                 static_cast<std::uint16_t>(highfreq * kRumbleScale),
                                 kRumbleDurationMs);
    }

private:
    SDL_Gamepad* gamepad_ = nullptr;
    std::string name_;
    bool has_accel_ = false;
    bool has_gyro_ = false;
    bool has_rumble_ = false;
};

} // namespace

std::unique_ptr<DeviceSource> make_sdl_device_source(std::int64_t instance_id)
{
    return std::make_unique<SdlDeviceSource>(instance_id);
}

struct InputSystem::Entry
{
    // PadBridge holds a reference to the PadSystem, so it is neither assignable
    // nor default constructible, and an entry has to be built in one go.
    Entry(SDL_JoystickID instance_id, std::unique_ptr<Controller> controller_in,
          pad::PadSystem& pads, u32 port)
        : instance_id(instance_id), controller(std::move(controller_in)), bridge(pads, port)
    {
    }

    SDL_JoystickID instance_id = 0;
    std::unique_ptr<Controller> controller;
    PadBridge bridge;
};

InputSystem::InputSystem(pad::PadSystem& pads, DeviceSourceFactory factory)
    : pads_(pads), factory_(std::move(factory))
{
    // SDL's gamepad subsystem is process-global, so this owns it for as long as it
    // lives rather than leaving it to whoever created the InputSystem. SDL_Init is
    // itself counted, so a second InputSystem built while the first is alive is
    // fine and only the last one out quits it.
    if (SDL_InitSubSystem(SDL_INIT_GAMEPAD))
        owns_subsystem_ = true;
}

InputSystem::~InputSystem()
{
    // Released first, so every pad is detached before its device is closed.
    entries_.clear();
    if (owns_subsystem_)
        SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
}

void InputSystem::poll()
{
    for (auto& entry : entries_)
    {
        // PadBridge::poll attaches on the first good read, detaches when the
        // device goes, and applies the state in between. Doing that by hand here
        // would risk the device's idea of being attached drifting out of step with
        // the pad model's.
        if (entry->bridge.poll(*entry->controller))
            entry->bridge.sync_actuators(*entry->controller);
    }

    // Whatever dropped out frees its port and its claim, so the enumeration below
    // can reuse both.
    for (auto it = entries_.begin(); it != entries_.end();)
    {
        if ((*it)->bridge.connected())
            ++it;
        else
            it = entries_.erase(it);
    }

    // Enumerated rather than tracked through SDL's events, so a controller that was
    // already attached when the emulator started is found too, and so this layer
    // does not depend on anything pumping SDL's event queue.
    int count = 0;
    const SDL_JoystickID* ids = SDL_GetGamepads(&count);
    if (!ids)
        return;
    // Copied, because the enumeration below opens handles and must not be reading
    // SDL's list while it is busy.
    const std::vector<SDL_JoystickID> present(ids, ids + count);

    for (const SDL_JoystickID id : present)
    {
        bool claimed = false;
        for (const auto& entry : entries_)
        {
            if (entry->instance_id == id)
            {
                claimed = true;
                break;
            }
        }
        if (claimed)
            continue;

        auto source = factory_ ? factory_(id) : make_sdl_device_source(id);
        auto controller = std::make_unique<Controller>(std::move(source));
        HostState state;
        if (!controller->poll(state))
            continue; // present but not something this host can drive

        // The lowest port the pad model will accept and nobody is using, so pads
        // land in a predictable order rather than in whichever order devices
        // happened to appear.
        constexpr u32 kNoPort = pad::kCellMaxPads;
        u32 port = kNoPort;
        for (u32 candidate = 0; candidate < pad::kCellMaxPads; candidate++)
        {
            if (!pads_.valid_clamped_port(candidate))
                continue;
            bool taken = false;
            for (const auto& entry : entries_)
            {
                if (entry->bridge.port() == candidate)
                {
                    taken = true;
                    break;
                }
            }
            if (!taken)
            {
                port = candidate;
                break;
            }
        }
        if (port == kNoPort)
            break; // no room; try again after something is unplugged

        auto entry = std::make_unique<Entry>(id, std::move(controller), pads_, port);
        entry->bridge.poll(*entry->controller);
        entries_.push_back(std::move(entry));
    }
}

u32 InputSystem::connected() const
{
    u32 count = 0;
    for (const auto& entry : entries_)
    {
        if (entry->bridge.connected())
            count++;
    }
    return count;
}

} // namespace cellforge::input::sdl
