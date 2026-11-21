#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

namespace {

using Row = std::map<std::string, std::string>;

const std::array<const char*, 13> kRequiredColumns{
    "title",      "kind",      "source",       "boot",    "menu",    "gameplay",
    "graphics",   "audio",     "input",        "save",    "performance",
    "known_issues", "evidence"};

const std::array<const char*, 8> kStatusFields{
    "boot", "menu", "gameplay", "graphics", "audio", "input", "save", "performance"};

const std::array<const char*, 4> kStatuses{"YES", "PARTIAL", "NO", "UNKNOWN"};

const std::array<const char*, 5> kLocalSamples{
    "gs_gcm_basic_triangle", "gs_gcm_cube", "gs_gcm_handle_system_cmd",
    "gs_gcm_hello_world", "gs_gcm_tetris"};

const char* const kCommercialTitle = "JoJo's Bizarre Adventure - All Star Battle.iso";

std::vector<std::string> split_tsv(const std::string& line)
{
	std::vector<std::string> values;
	std::stringstream stream(line);
	std::string value;
	while (std::getline(stream, value, '\t'))
	{
		values.push_back(value);
	}
	return values;
}

std::vector<Row> load_rows()
{
	std::ifstream input(std::string(CELLFORGE_MATRIX_TEST_DATA_DIR) + "/compatibility_matrix.tsv");
	std::vector<Row> rows;
	std::string line;
	if (!std::getline(input, line))
	{
		return rows;
	}

	const std::vector<std::string> header = split_tsv(line);
	while (std::getline(input, line))
	{
		if (line.empty())
		{
			continue;
		}

		const std::vector<std::string> values = split_tsv(line);
		Row row;
		for (std::size_t i = 0; i < header.size() && i < values.size(); ++i)
		{
			row[header[i]] = values[i];
		}
		rows.push_back(row);
	}
	return rows;
}

std::string value_of(const Row& row, const std::string& key)
{
	const auto it = row.find(key);
	return it == row.end() ? std::string{} : it->second;
}

const Row* find_row(const std::vector<Row>& rows, const std::string& title)
{
	for (const Row& row : rows)
	{
		if (value_of(row, "title") == title)
		{
			return &row;
		}
	}
	return nullptr;
}

std::string read_file(const char* path)
{
	std::ifstream input(path);
	std::stringstream buffer;
	buffer << input.rdbuf();
	return buffer.str();
}

bool contains(const std::string& text, const std::string& value)
{
	return text.find(value) != std::string::npos;
}

bool is_status(const std::string& value)
{
	return std::find(kStatuses.begin(), kStatuses.end(), value) != kStatuses.end();
}

}

TEST(CompatibilityMatrix, SchemaHasRequiredFields)
{
	const std::vector<Row> rows = load_rows();
	ASSERT_FALSE(rows.empty());
	for (const Row& row : rows)
	{
		EXPECT_EQ(row.size(), kRequiredColumns.size()) << value_of(row, "title");
		for (const char* column : kRequiredColumns)
		{
			EXPECT_TRUE(row.contains(column)) << value_of(row, "title") << "." << column;
		}
	}
}

TEST(CompatibilityMatrix, StatusesUseDocumentedValues)
{
	const std::vector<Row> rows = load_rows();
	ASSERT_FALSE(rows.empty());
	for (const Row& row : rows)
	{
		for (const char* field : kStatusFields)
		{
			const std::string value = value_of(row, field);
			EXPECT_TRUE(is_status(value)) << value_of(row, "title") << "." << field << "=" << value;
		}
	}
}

TEST(CompatibilityMatrix, ContainsFiveLocalGcmSamples)
{
	const std::vector<Row> rows = load_rows();
	ASSERT_FALSE(rows.empty());
	EXPECT_EQ(rows.size(), 6u);
	for (const char* sample : kLocalSamples)
	{
		EXPECT_NE(find_row(rows, sample), nullptr) << sample;
	}
}

TEST(CompatibilityMatrix, LocalSamplesUseConservativeStatuses)
{
	const std::vector<Row> rows = load_rows();
	ASSERT_FALSE(rows.empty());
	for (const char* sample : kLocalSamples)
	{
		const Row* row = find_row(rows, sample);
		ASSERT_NE(row, nullptr) << sample;
		EXPECT_EQ(value_of(*row, "kind"), "local_homebrew") << sample;
		EXPECT_EQ(value_of(*row, "boot"), "YES") << sample;
		EXPECT_EQ(value_of(*row, "menu"), "UNKNOWN") << sample;
		EXPECT_EQ(value_of(*row, "graphics"), "PARTIAL") << sample;
		EXPECT_EQ(value_of(*row, "audio"), "UNKNOWN") << sample;
		EXPECT_EQ(value_of(*row, "save"), "UNKNOWN") << sample;
		EXPECT_EQ(value_of(*row, "performance"), "UNKNOWN") << sample;

		if (std::string(sample) == "gs_gcm_tetris")
		{
			EXPECT_EQ(value_of(*row, "gameplay"), "PARTIAL") << sample;
			EXPECT_EQ(value_of(*row, "input"), "PARTIAL") << sample;
		}
		else
		{
			EXPECT_EQ(value_of(*row, "gameplay"), "UNKNOWN") << sample;
			EXPECT_EQ(value_of(*row, "input"), "UNKNOWN") << sample;
		}
	}
}

TEST(CompatibilityMatrix, CommercialIsoRowMakesNoCompatibilityClaim)
{
	const std::vector<Row> rows = load_rows();
	ASSERT_FALSE(rows.empty());
	const Row* row = find_row(rows, kCommercialTitle);
	ASSERT_NE(row, nullptr);
	EXPECT_EQ(value_of(*row, "kind"), "commercial_local_iso");
	for (const char* field : kStatusFields)
	{
		EXPECT_EQ(value_of(*row, field), "UNKNOWN") << field;
	}
	EXPECT_TRUE(contains(value_of(*row, "known_issues"), "no compatibility claim"));
}

TEST(CompatibilityMatrix, LocalSampleEvidencePathsExist)
{
	const std::vector<Row> rows = load_rows();
	ASSERT_FALSE(rows.empty());
	const std::filesystem::path data_dir(CELLFORGE_GCM_TEST_DATA_DIR);
	for (const char* sample : kLocalSamples)
	{
		const Row* row = find_row(rows, sample);
		ASSERT_NE(row, nullptr) << sample;
		const std::filesystem::path path = data_dir / std::filesystem::path(value_of(*row, "source")).filename();
		EXPECT_TRUE(std::filesystem::exists(path)) << path;
	}
}

TEST(CompatibilityMatrix, DocsMirrorData)
{
	const std::vector<Row> rows = load_rows();
	ASSERT_FALSE(rows.empty());
	const std::string docs = read_file(CELLFORGE_MATRIX_DOCS_PATH);
	ASSERT_FALSE(docs.empty());
	for (const Row& row : rows)
	{
		EXPECT_TRUE(contains(docs, value_of(row, "title"))) << value_of(row, "title");
	}
	for (const char* column : kRequiredColumns)
	{
		if (std::string(column) == "source")
		{
			continue;
		}
		EXPECT_TRUE(contains(docs, column)) << column;
	}
}

TEST(CompatibilityMatrix, GameXExampleIsNotATitleRow)
{
	const std::vector<Row> rows = load_rows();
	ASSERT_FALSE(rows.empty());
	EXPECT_EQ(find_row(rows, "Game X"), nullptr);
}
