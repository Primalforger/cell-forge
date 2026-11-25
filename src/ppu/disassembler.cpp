#include "disassembler.h"

#include <iomanip>
#include <sstream>

namespace cellforge::ppu {
namespace {

std::string signed_hex(std::int64_t value)
{
    std::ostringstream out;
    if (value < 0)
    {
        out << '-';
    }
    const auto magnitude = value < 0 ? static_cast<std::uint64_t>(-(value + 1)) + 1
                                     : static_cast<std::uint64_t>(value);
    out << "0x" << std::hex << magnitude;
    return out.str();
}

template <typename... Parts>
void append_parts(std::ostringstream& out, Parts&&... parts)
{
    ((out << parts), ...);
}

bool is_signed_d_form(PpuOpcode op)
{
    switch (op)
    {
    case PpuOpcode::MULLI:
    case PpuOpcode::SUBFIC:
    case PpuOpcode::ADDIC:
    case PpuOpcode::ADDI:
    case PpuOpcode::ADDIS:
        return true;
    default:
        return false;
    }
}

bool is_unsigned_d_form(PpuOpcode op)
{
    switch (op)
    {
    case PpuOpcode::ORI:
    case PpuOpcode::ORIS:
    case PpuOpcode::XORI:
    case PpuOpcode::XORIS:
    case PpuOpcode::ANDI:
    case PpuOpcode::ANDIS:
        return true;
    default:
        return false;
    }
}

bool is_gpr_d_load_store(PpuOpcode op)
{
    switch (op)
    {
    case PpuOpcode::LWZ:
    case PpuOpcode::LWZU:
    case PpuOpcode::LBZ:
    case PpuOpcode::LBZU:
    case PpuOpcode::STW:
    case PpuOpcode::STWU:
    case PpuOpcode::STB:
    case PpuOpcode::STBU:
    case PpuOpcode::LHZ:
    case PpuOpcode::LHZU:
    case PpuOpcode::LHA:
    case PpuOpcode::LHAU:
    case PpuOpcode::STH:
    case PpuOpcode::STHU:
        return true;
    default:
        return false;
    }
}

bool is_fpr_d_load_store(PpuOpcode op)
{
    switch (op)
    {
    case PpuOpcode::LFS:
    case PpuOpcode::LFSU:
    case PpuOpcode::LFD:
    case PpuOpcode::LFDU:
    case PpuOpcode::STFS:
    case PpuOpcode::STFSU:
    case PpuOpcode::STFD:
    case PpuOpcode::STFDU:
        return true;
    default:
        return false;
    }
}

bool is_ds_load_store(PpuOpcode op)
{
    switch (op)
    {
    case PpuOpcode::LD:
    case PpuOpcode::LDU:
    case PpuOpcode::LWA:
    case PpuOpcode::STD:
    case PpuOpcode::STDU:
        return true;
    default:
        return false;
    }
}

bool is_x_gpr_form(PpuOpcode op)
{
    switch (op)
    {
    case PpuOpcode::ADD:
    case PpuOpcode::ADDC:
    case PpuOpcode::ADDE:
    case PpuOpcode::ADDME:
    case PpuOpcode::ADDZE:
    case PpuOpcode::SUBF:
    case PpuOpcode::SUBFC:
    case PpuOpcode::SUBFE:
    case PpuOpcode::SUBFME:
    case PpuOpcode::SUBFZE:
    case PpuOpcode::NEG:
    case PpuOpcode::AND:
    case PpuOpcode::ANDC:
    case PpuOpcode::NAND:
    case PpuOpcode::OR:
    case PpuOpcode::ORC:
    case PpuOpcode::NOR:
    case PpuOpcode::XOR:
    case PpuOpcode::EQV:
    case PpuOpcode::CNTLZW:
    case PpuOpcode::CNTLZD:
    case PpuOpcode::SLW:
    case PpuOpcode::SLD:
    case PpuOpcode::SRW:
    case PpuOpcode::SRD:
    case PpuOpcode::SRAW:
    case PpuOpcode::SRAWI:
    case PpuOpcode::SRAD:
    case PpuOpcode::SRADI:
    case PpuOpcode::EXTSB:
    case PpuOpcode::EXTSH:
    case PpuOpcode::EXTSW:
    case PpuOpcode::MULHW:
    case PpuOpcode::MULHWU:
    case PpuOpcode::MULHD:
    case PpuOpcode::MULHDU:
    case PpuOpcode::MULLW:
    case PpuOpcode::MULLD:
    case PpuOpcode::DIVW:
    case PpuOpcode::DIVWU:
    case PpuOpcode::DIVD:
    case PpuOpcode::DIVDU:
        return true;
    default:
        return false;
    }
}

bool is_x_mem_form(PpuOpcode op)
{
    switch (op)
    {
    case PpuOpcode::LBZX:
    case PpuOpcode::LBZUX:
    case PpuOpcode::LHZX:
    case PpuOpcode::LHZUX:
    case PpuOpcode::LHAX:
    case PpuOpcode::LHAUX:
    case PpuOpcode::LWZX:
    case PpuOpcode::LWZUX:
    case PpuOpcode::LDX:
    case PpuOpcode::LDUX:
    case PpuOpcode::LWAX:
    case PpuOpcode::LWAUX:
    case PpuOpcode::LWARX:
    case PpuOpcode::LDARX:
    case PpuOpcode::STBX:
    case PpuOpcode::STBUX:
    case PpuOpcode::STHX:
    case PpuOpcode::STHUX:
    case PpuOpcode::STWX:
    case PpuOpcode::STWUX:
    case PpuOpcode::STDX:
    case PpuOpcode::STDUX:
    case PpuOpcode::STWCX:
    case PpuOpcode::STDCX:
    case PpuOpcode::LFSX:
    case PpuOpcode::LFSUX:
    case PpuOpcode::LFDX:
    case PpuOpcode::LFDUX:
    case PpuOpcode::STFSX:
    case PpuOpcode::STFSUX:
    case PpuOpcode::STFDX:
    case PpuOpcode::STFDUX:
    case PpuOpcode::STFIWX:
        return true;
    default:
        return false;
    }
}

bool is_fpr_form(PpuOpcode op)
{
    switch (op)
    {
    case PpuOpcode::FADD:
    case PpuOpcode::FADDS:
    case PpuOpcode::FSUB:
    case PpuOpcode::FSUBS:
    case PpuOpcode::FMUL:
    case PpuOpcode::FMULS:
    case PpuOpcode::FDIV:
    case PpuOpcode::FDIVS:
    case PpuOpcode::FSQRT:
    case PpuOpcode::FSQRTS:
    case PpuOpcode::FMADD:
    case PpuOpcode::FMADDS:
    case PpuOpcode::FMSUB:
    case PpuOpcode::FMSUBS:
    case PpuOpcode::FNMSUB:
    case PpuOpcode::FNMSUBS:
    case PpuOpcode::FNMADD:
    case PpuOpcode::FNMADDS:
    case PpuOpcode::FSEL:
    case PpuOpcode::FRES:
    case PpuOpcode::FRSQRTE:
    case PpuOpcode::FRSP:
    case PpuOpcode::FMR:
    case PpuOpcode::FNEG:
    case PpuOpcode::FABS:
    case PpuOpcode::FNABS:
    case PpuOpcode::FCMPU:
    case PpuOpcode::FCMPO:
    case PpuOpcode::FCTIW:
    case PpuOpcode::FCTIWZ:
    case PpuOpcode::FCTID:
    case PpuOpcode::FCTIDZ:
    case PpuOpcode::FCFID:
        return true;
    default:
        return false;
    }
}

bool is_vector_form(PpuOpcode op)
{
    switch (op)
    {
    case PpuOpcode::VXOR:
    case PpuOpcode::VOR:
    case PpuOpcode::VADDUBM:
    case PpuOpcode::VSUBUBM:
    case PpuOpcode::VSUBUBS:
    case PpuOpcode::VSUBSBS:
    case PpuOpcode::VSUM4SHS:
    case PpuOpcode::VSPLTISW:
    case PpuOpcode::VCFSX:
    case PpuOpcode::VSLDOI:
    case PpuOpcode::VSLB:
    case PpuOpcode::VSLO:
    case PpuOpcode::VSLW:
    case PpuOpcode::VSPLTW:
    case PpuOpcode::VADDFP:
    case PpuOpcode::VMADDFP:
    case PpuOpcode::VRSQRTEFP:
    case PpuOpcode::VREFP:
    case PpuOpcode::VSUBFP:
    case PpuOpcode::VNMSUBFP:
    case PpuOpcode::VPERM:
    case PpuOpcode::VANDC:
    case PpuOpcode::VSEL:
    case PpuOpcode::VCMPEQFP:
    case PpuOpcode::VCMPGTFP:
    case PpuOpcode::VPKSHSS:
    case PpuOpcode::VMRGHB:
    case PpuOpcode::VMULEUB:
    case PpuOpcode::VMRGHW:
    case PpuOpcode::VMRGLW:
    case PpuOpcode::LVX:
    case PpuOpcode::STVX:
    case PpuOpcode::LVLX:
    case PpuOpcode::LVRX:
    case PpuOpcode::STVLX:
    case PpuOpcode::STVRX:
    case PpuOpcode::STVEWX:
        return true;
    default:
        return false;
    }
}

bool is_no_operand(PpuOpcode op)
{
    switch (op)
    {
    case PpuOpcode::EIEIO:
    case PpuOpcode::SYNC:
    case PpuOpcode::SYNC_L:
    case PpuOpcode::ISYNC:
        return true;
    default:
        return false;
    }
}

}

std::string ppu_opcode_name(PpuOpcode op)
{
#define CELLFORGE_PPU_OPCODE_CASE(name)                                                            \
    case PpuOpcode::name:                                                                           \
        return #name
    switch (op)
    {
        CELLFORGE_PPU_OPCODE_CASE(UNK);
        CELLFORGE_PPU_OPCODE_CASE(MULLI);
        CELLFORGE_PPU_OPCODE_CASE(SUBFIC);
        CELLFORGE_PPU_OPCODE_CASE(CMPLI);
        CELLFORGE_PPU_OPCODE_CASE(CMPI);
        CELLFORGE_PPU_OPCODE_CASE(ADDIC);
        CELLFORGE_PPU_OPCODE_CASE(ADDI);
        CELLFORGE_PPU_OPCODE_CASE(ADDIS);
        CELLFORGE_PPU_OPCODE_CASE(ORI);
        CELLFORGE_PPU_OPCODE_CASE(ORIS);
        CELLFORGE_PPU_OPCODE_CASE(XORI);
        CELLFORGE_PPU_OPCODE_CASE(XORIS);
        CELLFORGE_PPU_OPCODE_CASE(ANDI);
        CELLFORGE_PPU_OPCODE_CASE(ANDIS);
        CELLFORGE_PPU_OPCODE_CASE(B);
        CELLFORGE_PPU_OPCODE_CASE(BC);
        CELLFORGE_PPU_OPCODE_CASE(RLWIMI);
        CELLFORGE_PPU_OPCODE_CASE(RLWINM);
        CELLFORGE_PPU_OPCODE_CASE(RLWNM);
        CELLFORGE_PPU_OPCODE_CASE(RLDICL);
        CELLFORGE_PPU_OPCODE_CASE(RLDICR);
        CELLFORGE_PPU_OPCODE_CASE(RLDIC);
        CELLFORGE_PPU_OPCODE_CASE(RLDIMI);
        CELLFORGE_PPU_OPCODE_CASE(RLDCL);
        CELLFORGE_PPU_OPCODE_CASE(RLDCR);
        CELLFORGE_PPU_OPCODE_CASE(ADD);
        CELLFORGE_PPU_OPCODE_CASE(ADDC);
        CELLFORGE_PPU_OPCODE_CASE(ADDE);
        CELLFORGE_PPU_OPCODE_CASE(ADDME);
        CELLFORGE_PPU_OPCODE_CASE(ADDZE);
        CELLFORGE_PPU_OPCODE_CASE(SUBF);
        CELLFORGE_PPU_OPCODE_CASE(SUBFC);
        CELLFORGE_PPU_OPCODE_CASE(SUBFE);
        CELLFORGE_PPU_OPCODE_CASE(SUBFME);
        CELLFORGE_PPU_OPCODE_CASE(SUBFZE);
        CELLFORGE_PPU_OPCODE_CASE(NEG);
        CELLFORGE_PPU_OPCODE_CASE(AND);
        CELLFORGE_PPU_OPCODE_CASE(ANDC);
        CELLFORGE_PPU_OPCODE_CASE(NAND);
        CELLFORGE_PPU_OPCODE_CASE(OR);
        CELLFORGE_PPU_OPCODE_CASE(ORC);
        CELLFORGE_PPU_OPCODE_CASE(NOR);
        CELLFORGE_PPU_OPCODE_CASE(XOR);
        CELLFORGE_PPU_OPCODE_CASE(EQV);
        CELLFORGE_PPU_OPCODE_CASE(CMP);
        CELLFORGE_PPU_OPCODE_CASE(CMPL);
        CELLFORGE_PPU_OPCODE_CASE(CNTLZW);
        CELLFORGE_PPU_OPCODE_CASE(CNTLZD);
        CELLFORGE_PPU_OPCODE_CASE(SLW);
        CELLFORGE_PPU_OPCODE_CASE(SLD);
        CELLFORGE_PPU_OPCODE_CASE(SRW);
        CELLFORGE_PPU_OPCODE_CASE(SRD);
        CELLFORGE_PPU_OPCODE_CASE(SRAW);
        CELLFORGE_PPU_OPCODE_CASE(SRAWI);
        CELLFORGE_PPU_OPCODE_CASE(SRAD);
        CELLFORGE_PPU_OPCODE_CASE(SRADI);
        CELLFORGE_PPU_OPCODE_CASE(EXTSB);
        CELLFORGE_PPU_OPCODE_CASE(EXTSH);
        CELLFORGE_PPU_OPCODE_CASE(EXTSW);
        CELLFORGE_PPU_OPCODE_CASE(MULHW);
        CELLFORGE_PPU_OPCODE_CASE(MULHWU);
        CELLFORGE_PPU_OPCODE_CASE(MULHD);
        CELLFORGE_PPU_OPCODE_CASE(MULHDU);
        CELLFORGE_PPU_OPCODE_CASE(MULLW);
        CELLFORGE_PPU_OPCODE_CASE(MULLD);
        CELLFORGE_PPU_OPCODE_CASE(DIVW);
        CELLFORGE_PPU_OPCODE_CASE(DIVWU);
        CELLFORGE_PPU_OPCODE_CASE(DIVD);
        CELLFORGE_PPU_OPCODE_CASE(DIVDU);
        CELLFORGE_PPU_OPCODE_CASE(TW);
        CELLFORGE_PPU_OPCODE_CASE(TD);
        CELLFORGE_PPU_OPCODE_CASE(TWI);
        CELLFORGE_PPU_OPCODE_CASE(TDI);
        CELLFORGE_PPU_OPCODE_CASE(MFSPR);
        CELLFORGE_PPU_OPCODE_CASE(MTSPR);
        CELLFORGE_PPU_OPCODE_CASE(MFTB);
        CELLFORGE_PPU_OPCODE_CASE(MFCR);
        CELLFORGE_PPU_OPCODE_CASE(MFOCRF);
        CELLFORGE_PPU_OPCODE_CASE(MTOCRF);
        CELLFORGE_PPU_OPCODE_CASE(MTCRF);
        CELLFORGE_PPU_OPCODE_CASE(LBZX);
        CELLFORGE_PPU_OPCODE_CASE(LBZUX);
        CELLFORGE_PPU_OPCODE_CASE(LHZX);
        CELLFORGE_PPU_OPCODE_CASE(LHZUX);
        CELLFORGE_PPU_OPCODE_CASE(LHAX);
        CELLFORGE_PPU_OPCODE_CASE(LHAUX);
        CELLFORGE_PPU_OPCODE_CASE(LWZX);
        CELLFORGE_PPU_OPCODE_CASE(LWZUX);
        CELLFORGE_PPU_OPCODE_CASE(LDX);
        CELLFORGE_PPU_OPCODE_CASE(LDUX);
        CELLFORGE_PPU_OPCODE_CASE(LWAX);
        CELLFORGE_PPU_OPCODE_CASE(LWAUX);
        CELLFORGE_PPU_OPCODE_CASE(LWARX);
        CELLFORGE_PPU_OPCODE_CASE(LDARX);
        CELLFORGE_PPU_OPCODE_CASE(STBX);
        CELLFORGE_PPU_OPCODE_CASE(STBUX);
        CELLFORGE_PPU_OPCODE_CASE(STHX);
        CELLFORGE_PPU_OPCODE_CASE(STHUX);
        CELLFORGE_PPU_OPCODE_CASE(STWX);
        CELLFORGE_PPU_OPCODE_CASE(STWUX);
        CELLFORGE_PPU_OPCODE_CASE(STDX);
        CELLFORGE_PPU_OPCODE_CASE(STDUX);
        CELLFORGE_PPU_OPCODE_CASE(STWCX);
        CELLFORGE_PPU_OPCODE_CASE(STDCX);
        CELLFORGE_PPU_OPCODE_CASE(LFSX);
        CELLFORGE_PPU_OPCODE_CASE(LFSUX);
        CELLFORGE_PPU_OPCODE_CASE(LFDX);
        CELLFORGE_PPU_OPCODE_CASE(LFDUX);
        CELLFORGE_PPU_OPCODE_CASE(STFSX);
        CELLFORGE_PPU_OPCODE_CASE(STFSUX);
        CELLFORGE_PPU_OPCODE_CASE(STFDX);
        CELLFORGE_PPU_OPCODE_CASE(STFDUX);
        CELLFORGE_PPU_OPCODE_CASE(STFIWX);
        CELLFORGE_PPU_OPCODE_CASE(LWBRX);
        CELLFORGE_PPU_OPCODE_CASE(LHBRX);
        CELLFORGE_PPU_OPCODE_CASE(LDBRX);
        CELLFORGE_PPU_OPCODE_CASE(STWBRX);
        CELLFORGE_PPU_OPCODE_CASE(STHBRX);
        CELLFORGE_PPU_OPCODE_CASE(STDBRX);
        CELLFORGE_PPU_OPCODE_CASE(LSWX);
        CELLFORGE_PPU_OPCODE_CASE(LSWI);
        CELLFORGE_PPU_OPCODE_CASE(STSWX);
        CELLFORGE_PPU_OPCODE_CASE(STSWI);
        CELLFORGE_PPU_OPCODE_CASE(DCBZ);
        CELLFORGE_PPU_OPCODE_CASE(DCBI);
        CELLFORGE_PPU_OPCODE_CASE(DCBF);
        CELLFORGE_PPU_OPCODE_CASE(DCBST);
        CELLFORGE_PPU_OPCODE_CASE(DCBT);
        CELLFORGE_PPU_OPCODE_CASE(DCBTST);
        CELLFORGE_PPU_OPCODE_CASE(ICBI);
        CELLFORGE_PPU_OPCODE_CASE(EIEIO);
        CELLFORGE_PPU_OPCODE_CASE(SYNC);
        CELLFORGE_PPU_OPCODE_CASE(SYNC_L);
        CELLFORGE_PPU_OPCODE_CASE(ISYNC);
        CELLFORGE_PPU_OPCODE_CASE(MFVSCR);
        CELLFORGE_PPU_OPCODE_CASE(MTVSCR);
        CELLFORGE_PPU_OPCODE_CASE(NOP);
        CELLFORGE_PPU_OPCODE_CASE(MCRF);
        CELLFORGE_PPU_OPCODE_CASE(BCLR);
        CELLFORGE_PPU_OPCODE_CASE(BCCTR);
        CELLFORGE_PPU_OPCODE_CASE(CRAND);
        CELLFORGE_PPU_OPCODE_CASE(CRANDC);
        CELLFORGE_PPU_OPCODE_CASE(CREQV);
        CELLFORGE_PPU_OPCODE_CASE(CRNAND);
        CELLFORGE_PPU_OPCODE_CASE(CRNOR);
        CELLFORGE_PPU_OPCODE_CASE(CROR);
        CELLFORGE_PPU_OPCODE_CASE(CRORC);
        CELLFORGE_PPU_OPCODE_CASE(CRXOR);
        CELLFORGE_PPU_OPCODE_CASE(LWZ);
        CELLFORGE_PPU_OPCODE_CASE(LWZU);
        CELLFORGE_PPU_OPCODE_CASE(LBZ);
        CELLFORGE_PPU_OPCODE_CASE(LBZU);
        CELLFORGE_PPU_OPCODE_CASE(STW);
        CELLFORGE_PPU_OPCODE_CASE(STWU);
        CELLFORGE_PPU_OPCODE_CASE(STB);
        CELLFORGE_PPU_OPCODE_CASE(STBU);
        CELLFORGE_PPU_OPCODE_CASE(LHZ);
        CELLFORGE_PPU_OPCODE_CASE(LHZU);
        CELLFORGE_PPU_OPCODE_CASE(LHA);
        CELLFORGE_PPU_OPCODE_CASE(LHAU);
        CELLFORGE_PPU_OPCODE_CASE(STH);
        CELLFORGE_PPU_OPCODE_CASE(STHU);
        CELLFORGE_PPU_OPCODE_CASE(LMW);
        CELLFORGE_PPU_OPCODE_CASE(STMW);
        CELLFORGE_PPU_OPCODE_CASE(LFS);
        CELLFORGE_PPU_OPCODE_CASE(LFSU);
        CELLFORGE_PPU_OPCODE_CASE(LFD);
        CELLFORGE_PPU_OPCODE_CASE(LFDU);
        CELLFORGE_PPU_OPCODE_CASE(STFS);
        CELLFORGE_PPU_OPCODE_CASE(STFSU);
        CELLFORGE_PPU_OPCODE_CASE(STFD);
        CELLFORGE_PPU_OPCODE_CASE(STFDU);
        CELLFORGE_PPU_OPCODE_CASE(LD);
        CELLFORGE_PPU_OPCODE_CASE(LDU);
        CELLFORGE_PPU_OPCODE_CASE(LWA);
        CELLFORGE_PPU_OPCODE_CASE(STD);
        CELLFORGE_PPU_OPCODE_CASE(STDU);
        CELLFORGE_PPU_OPCODE_CASE(FADD);
        CELLFORGE_PPU_OPCODE_CASE(FADDS);
        CELLFORGE_PPU_OPCODE_CASE(FSUB);
        CELLFORGE_PPU_OPCODE_CASE(FSUBS);
        CELLFORGE_PPU_OPCODE_CASE(FMUL);
        CELLFORGE_PPU_OPCODE_CASE(FMULS);
        CELLFORGE_PPU_OPCODE_CASE(FDIV);
        CELLFORGE_PPU_OPCODE_CASE(FDIVS);
        CELLFORGE_PPU_OPCODE_CASE(FSQRT);
        CELLFORGE_PPU_OPCODE_CASE(FSQRTS);
        CELLFORGE_PPU_OPCODE_CASE(FMADD);
        CELLFORGE_PPU_OPCODE_CASE(FMADDS);
        CELLFORGE_PPU_OPCODE_CASE(FMSUB);
        CELLFORGE_PPU_OPCODE_CASE(FMSUBS);
        CELLFORGE_PPU_OPCODE_CASE(FNMSUB);
        CELLFORGE_PPU_OPCODE_CASE(FNMSUBS);
        CELLFORGE_PPU_OPCODE_CASE(FNMADD);
        CELLFORGE_PPU_OPCODE_CASE(FNMADDS);
        CELLFORGE_PPU_OPCODE_CASE(FSEL);
        CELLFORGE_PPU_OPCODE_CASE(FRES);
        CELLFORGE_PPU_OPCODE_CASE(FRSQRTE);
        CELLFORGE_PPU_OPCODE_CASE(FRSP);
        CELLFORGE_PPU_OPCODE_CASE(FMR);
        CELLFORGE_PPU_OPCODE_CASE(FNEG);
        CELLFORGE_PPU_OPCODE_CASE(FABS);
        CELLFORGE_PPU_OPCODE_CASE(FNABS);
        CELLFORGE_PPU_OPCODE_CASE(FCMPU);
        CELLFORGE_PPU_OPCODE_CASE(FCMPO);
        CELLFORGE_PPU_OPCODE_CASE(FCTIW);
        CELLFORGE_PPU_OPCODE_CASE(FCTIWZ);
        CELLFORGE_PPU_OPCODE_CASE(FCTID);
        CELLFORGE_PPU_OPCODE_CASE(FCTIDZ);
        CELLFORGE_PPU_OPCODE_CASE(FCFID);
        CELLFORGE_PPU_OPCODE_CASE(MFFS);
        CELLFORGE_PPU_OPCODE_CASE(MTFSB0);
        CELLFORGE_PPU_OPCODE_CASE(MTFSB1);
        CELLFORGE_PPU_OPCODE_CASE(MTFSF);
        CELLFORGE_PPU_OPCODE_CASE(MTFSFI);
        CELLFORGE_PPU_OPCODE_CASE(MCRFS);
        CELLFORGE_PPU_OPCODE_CASE(VXOR);
        CELLFORGE_PPU_OPCODE_CASE(VOR);
        CELLFORGE_PPU_OPCODE_CASE(VADDUBM);
        CELLFORGE_PPU_OPCODE_CASE(VSUBUBM);
        CELLFORGE_PPU_OPCODE_CASE(VSUBUBS);
        CELLFORGE_PPU_OPCODE_CASE(VSUBSBS);
        CELLFORGE_PPU_OPCODE_CASE(VSUM4SHS);
        CELLFORGE_PPU_OPCODE_CASE(VSPLTISW);
        CELLFORGE_PPU_OPCODE_CASE(VCFSX);
        CELLFORGE_PPU_OPCODE_CASE(VSLDOI);
        CELLFORGE_PPU_OPCODE_CASE(VSLB);
        CELLFORGE_PPU_OPCODE_CASE(VSLO);
        CELLFORGE_PPU_OPCODE_CASE(VSLW);
        CELLFORGE_PPU_OPCODE_CASE(VSPLTW);
        CELLFORGE_PPU_OPCODE_CASE(VADDFP);
        CELLFORGE_PPU_OPCODE_CASE(VMADDFP);
        CELLFORGE_PPU_OPCODE_CASE(VRSQRTEFP);
        CELLFORGE_PPU_OPCODE_CASE(VREFP);
        CELLFORGE_PPU_OPCODE_CASE(VSUBFP);
        CELLFORGE_PPU_OPCODE_CASE(VNMSUBFP);
        CELLFORGE_PPU_OPCODE_CASE(VPERM);
        CELLFORGE_PPU_OPCODE_CASE(VANDC);
        CELLFORGE_PPU_OPCODE_CASE(VSEL);
        CELLFORGE_PPU_OPCODE_CASE(VCMPEQFP);
        CELLFORGE_PPU_OPCODE_CASE(VCMPGTFP);
        CELLFORGE_PPU_OPCODE_CASE(VPKSHSS);
        CELLFORGE_PPU_OPCODE_CASE(VMRGHB);
        CELLFORGE_PPU_OPCODE_CASE(VMULEUB);
        CELLFORGE_PPU_OPCODE_CASE(VMRGHW);
        CELLFORGE_PPU_OPCODE_CASE(VMRGLW);
        CELLFORGE_PPU_OPCODE_CASE(LVX);
        CELLFORGE_PPU_OPCODE_CASE(STVX);
        CELLFORGE_PPU_OPCODE_CASE(LVLX);
        CELLFORGE_PPU_OPCODE_CASE(LVRX);
        CELLFORGE_PPU_OPCODE_CASE(STVLX);
        CELLFORGE_PPU_OPCODE_CASE(STVRX);
        CELLFORGE_PPU_OPCODE_CASE(STVEWX);
        CELLFORGE_PPU_OPCODE_CASE(SC);
    }
    return "UNK";
#undef CELLFORGE_PPU_OPCODE_CASE
}

std::string ppu_disassemble(std::uint32_t word, std::uint64_t pc)
{
    const PpuInstruction inst = ppu_decode(word);
    std::ostringstream out;
    out << ppu_opcode_name(inst.op);

    if (is_signed_d_form(inst.op))
    {
        append_parts(out, ' ', 'r', inst.rd, ",r", inst.ra, ',', signed_hex(inst.simm16));
    }
    else if (inst.op == PpuOpcode::CMPLI || inst.op == PpuOpcode::CMPI)
    {
        append_parts(out, " cr", inst.crfd, ",r", inst.ra, ",0x", std::hex, inst.uimm16,
                     inst.l10 ? ",64" : ",32");
    }
    else if (is_unsigned_d_form(inst.op))
    {
        append_parts(out, ' ', 'r', inst.ra, ",r", inst.rd, ",0x", std::hex, inst.uimm16);
    }
    else if (is_gpr_d_load_store(inst.op) || is_fpr_d_load_store(inst.op))
    {
        const char reg = is_gpr_d_load_store(inst.op) ? 'r' : 'f';
        append_parts(out, ' ', reg, inst.rd, ',', signed_hex(inst.simm16), '(', 'r', inst.ra, ')');
    }
    else if (is_ds_load_store(inst.op))
    {
        append_parts(out, ' ', 'r', inst.rd, ',', signed_hex(inst.ds), '(', 'r', inst.ra, ')');
    }
    else if (inst.op == PpuOpcode::B)
    {
        append_parts(out, " 0x", std::hex, pc + static_cast<std::uint64_t>(inst.li), " disp=",
                     signed_hex(inst.li));
    }
    else if (inst.op == PpuOpcode::BC || inst.op == PpuOpcode::BCLR || inst.op == PpuOpcode::BCCTR)
    {
        append_parts(out, " bo=", inst.bo, " bi=", inst.bi, " disp=", signed_hex(inst.bd));
    }
    else if (inst.op == PpuOpcode::RLWIMI || inst.op == PpuOpcode::RLWINM || inst.op == PpuOpcode::RLWNM)
    {
        append_parts(out, ' ', 'r', inst.rd, ",r", inst.ra, ',', inst.sh32, ',', inst.mb32, ',',
                     inst.me32);
    }
    else if (inst.op == PpuOpcode::RLDICL || inst.op == PpuOpcode::RLDICR ||
             inst.op == PpuOpcode::RLDIC || inst.op == PpuOpcode::RLDIMI ||
             inst.op == PpuOpcode::RLDCL || inst.op == PpuOpcode::RLDCR)
    {
        append_parts(out, ' ', 'r', inst.rd, ",r", inst.ra, ',', inst.sh64, ',', inst.mbe);
    }
    else if (inst.op == PpuOpcode::MFSPR || inst.op == PpuOpcode::MTSPR || inst.op == PpuOpcode::MFTB)
    {
        const std::uint32_t spr = ((inst.spr & 0x1fu) << 5) | ((inst.spr >> 5) & 0x1fu);
        append_parts(out, ' ', 'r', inst.rd, ",spr=0x", std::hex, std::setw(3), std::setfill('0'),
                     spr);
    }
    else if (inst.op == PpuOpcode::MFCR || inst.op == PpuOpcode::MFOCRF ||
             inst.op == PpuOpcode::MTOCRF || inst.op == PpuOpcode::MTCRF)
    {
        append_parts(out, ' ', 'r', inst.rd, ",crm=0x", std::hex, std::setw(2), std::setfill('0'),
                     inst.crm);
    }
    else if (inst.op == PpuOpcode::TWI || inst.op == PpuOpcode::TDI)
    {
        append_parts(out, " to=", inst.bo, ",r", inst.ra, ',', signed_hex(inst.simm16));
    }
    else if (inst.op == PpuOpcode::CMP || inst.op == PpuOpcode::CMPL ||
             inst.op == PpuOpcode::TW || inst.op == PpuOpcode::TD)
    {
        append_parts(out, " cr=", inst.crfd, ",to=", inst.bo, ",r", inst.ra, ",r", inst.rb);
    }
    else if (inst.op == PpuOpcode::SC)
    {
        append_parts(out, " lev=", inst.lev);
    }
    else if (is_x_gpr_form(inst.op))
    {
        append_parts(out, ' ', 'r', inst.rd, ",r", inst.ra, ",r", inst.rb);
    }
    else if (is_x_mem_form(inst.op))
    {
        append_parts(out, ' ', 'r', inst.rd, ",0(r", inst.ra, "),r", inst.rb);
    }
    else if (is_fpr_form(inst.op))
    {
        append_parts(out, ' ', 'f', inst.frd, ",f", inst.fra, ",f", inst.frb, ",f", inst.frc);
    }
    else if (inst.op == PpuOpcode::MFVSCR)
    {
        append_parts(out, ' ', 'v', inst.rd);
    }
    else if (inst.op == PpuOpcode::MTVSCR)
    {
        append_parts(out, ' ', 'v', inst.rb);
    }
    else if (is_vector_form(inst.op))
    {
        append_parts(out, ' ', 'v', inst.rd, ",v", inst.ra, ",v", inst.rb);
    }
    else if (inst.op == PpuOpcode::LMW || inst.op == PpuOpcode::STMW)
    {
        append_parts(out, ' ', 'r', inst.rd, ',', signed_hex(inst.simm16), '(', 'r', inst.ra, ')');
    }
    else if (!is_no_operand(inst.op))
    {
        append_parts(out, " rd=", inst.rd, " ra=", inst.ra, " rb=", inst.rb, " xo=0x", std::hex,
                     inst.xo);
    }

    if (inst.rc0 && (inst.op == PpuOpcode::ADDIC || is_x_gpr_form(inst.op) || is_fpr_form(inst.op)))
    {
        out << " rc=1";
    }
    if (inst.oe)
    {
        out << " oe=1";
    }
    if (inst.lk)
    {
        out << " lk=1";
    }
    append_parts(out, " raw=0x", std::hex, std::setw(8), std::setfill('0'), word);
    return out.str();
}

}
