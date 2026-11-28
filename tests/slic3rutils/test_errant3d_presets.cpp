#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <boost/filesystem.hpp>
#include <boost/nowide/fstream.hpp>
#include <nlohmann/json.hpp>
#include <iterator>
#include <string>

#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/Utils.hpp"
#include "slic3r/Utils/Errant3DService.hpp"

using namespace Slic3r;
namespace fs = boost::filesystem;

namespace {
struct PresetFixture {
    fs::path directory = fs::path(TEST_DATA_DIR).parent_path() / fs::unique_path(".errant3d-presets-%%%%-%%%%");
    std::string previous = data_dir();
    PresetBundle bundle;
    std::string staging;

    PresetFixture()
    {
        fs::create_directories(directory);
        set_data_dir(directory.string());
        bundle.update_user_presets_directory("errant3d-test");
        staging = (directory / "incoming.json").string();
    }

    ~PresetFixture()
    {
        set_data_dir(previous);
        boost::system::error_code ec;
        fs::remove_all(directory, ec);
    }

    void stage(const std::string& color)
    {
        DynamicPrintConfig config(bundle.filaments.default_preset().config);
        config.option<ConfigOptionStrings>("filament_settings_id", true)->values = {"Private PLA"};
        config.option<ConfigOptionString>("inherits", true)->value.clear();
        config.option<ConfigOptionStrings>("default_filament_colour", true)->values = {color};
        config.save_to_json(staging, "Private PLA", "User", "1.0.0");
    }

    void load_selected()
    {
        stage("#112233");
        REQUIRE(Errant3D::import_filament_preset(bundle, staging));
        REQUIRE(bundle.filaments.select_preset_by_name("Private PLA", true));
        REQUIRE_FALSE(bundle.filaments.current_is_dirty());
    }
};

std::string color(const Preset& preset)
{
    return preset.config.option<ConfigOptionStrings>("default_filament_colour")->values.front();
}
}

TEST_CASE("A remote filament update refreshes the clean editor and allows the next update", "[Errant3DPresets]")
{
    PresetFixture fixture;
    fixture.load_selected();
    for (const auto& next : {"#445566", "#778899"}) {
        fixture.stage(next);
        REQUIRE(Errant3D::import_filament_preset(fixture.bundle, fixture.staging));
        CHECK(color(fixture.bundle.filaments.get_selected_preset()) == next);
        CHECK(color(fixture.bundle.filaments.get_edited_preset()) == next);
        CHECK_FALSE(fixture.bundle.filaments.current_is_dirty());
    }
}

TEST_CASE("A remote filament update cannot replace unsaved editor changes", "[Errant3DPresets]")
{
    PresetFixture fixture;
    fixture.load_selected();
    fixture.bundle.filaments.get_edited_preset().config.option<ConfigOptionStrings>("default_filament_colour")->values = {"#abcdef"};
    REQUIRE(fixture.bundle.filaments.current_is_dirty());
    fixture.stage("#445566");
    CHECK_FALSE(Errant3D::import_filament_preset(fixture.bundle, fixture.staging));
    CHECK(color(fixture.bundle.filaments.get_selected_preset()) == "#112233");
    CHECK(color(fixture.bundle.filaments.get_edited_preset()) == "#abcdef");
}

TEST_CASE("A mixed identity filament snapshot leaves printer and process presets untouched", "[Errant3DPresets]")
{
    const auto conflicting = GENERATE("printer_settings_id", "print_settings_id");
    PresetFixture fixture;
    fixture.load_selected();
    auto& printers = fixture.bundle.printers;
    auto& prints = fixture.bundle.prints;
    printers.load_preset("", "Private PLA", printers.default_preset().config, false);
    prints.load_preset("", "Private PLA", prints.default_preset().config, false);
    const auto printer_before = printers.find_preset("Private PLA", false)->config;
    const auto print_before = prints.find_preset("Private PLA", false)->config;
    const auto printer_count = printers.size();
    const auto print_count = prints.size();
    fixture.stage("#445566");
    boost::nowide::ifstream input(fixture.staging);
    auto raw = nlohmann::json::parse(input);
    input.close();
    raw[conflicting] = "Private PLA";
    boost::nowide::ofstream(fixture.staging) << raw.dump();
    CHECK_FALSE(Errant3D::import_filament_preset(fixture.bundle, fixture.staging));
    CHECK(printers.size() == printer_count);
    CHECK(prints.size() == print_count);
    CHECK(printers.find_preset("Private PLA", false)->config == printer_before);
    CHECK(prints.find_preset("Private PLA", false)->config == print_before);
    CHECK(color(fixture.bundle.filaments.get_selected_preset()) == "#112233");
    CHECK_FALSE(fixture.bundle.filaments.current_is_dirty());
}

TEST_CASE("Printer and process snapshots import into their own native collections", "[Errant3DPresets]")
{
    const auto type = GENERATE(Preset::TYPE_PRINTER, Preset::TYPE_PRINT);
    PresetFixture fixture;
    auto& collection = type == Preset::TYPE_PRINTER ?
        static_cast<PresetCollection&>(fixture.bundle.printers) :
        static_cast<PresetCollection&>(fixture.bundle.prints);
    const std::string kind = type == Preset::TYPE_PRINTER ? "printer" : "process";
    const std::string identity = type == Preset::TYPE_PRINTER ? "printer_settings_id" : "print_settings_id";
    DynamicPrintConfig config(collection.default_preset().config);
    config.option<ConfigOptionString>(identity, true)->value = "Private profile";
    config.option<ConfigOptionString>("inherits", true)->value.clear();
    config.save_to_json(fixture.staging, "Private profile", "User", "1.0.0");
    const auto filament_count = fixture.bundle.filaments.size();
    REQUIRE(Errant3D::import_preset(fixture.bundle, fixture.staging, kind));
    REQUIRE(collection.select_preset_by_name("Private profile", true));
    CHECK_FALSE(collection.current_is_dirty());
    CHECK(collection.find_preset("Private profile", false)->is_user());
    CHECK(fixture.bundle.filaments.size() == filament_count);
    CHECK_FALSE(Errant3D::import_preset(fixture.bundle, fixture.staging, "filament"));
}
