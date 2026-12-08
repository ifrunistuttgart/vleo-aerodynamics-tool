/**
 * @file test_gpu_golden.cpp
 * @brief Bit-exact regression ("golden") test for every GPU output of the toolbox.
 *
 * It pins the current OpenGL results (Binary and CoP visibility, Pixel force, torque,
 * wetted and projected area, the pressure image, and PixelProjectedArea) for fixed
 * geometries, directions and pixel counts. Floats are compared by bit pattern, so any
 * change at all fails the test. This is valid because the GPU reductions are
 * deterministic; each case is evaluated twice per run to prove that on the current
 * machine.
 *
 * The reference file (golden/gpu_golden.txt) is specific to the GPU and driver it was
 * recorded on. On another machine the comparison can fail without any code change. Then
 * re-record there and review the diff:
 *
 *     $env:VAT_GOLDEN_RECORD = "1"; pixi run ctest --preset dev -L golden
 *
 * (record mode writes the file instead of comparing. Every test merges its cases into
 * the file, so delete golden/gpu_golden.txt first to drop stale cases, and run the whole
 * label so that every case is recorded).
 *
 * The backend-abstraction steps M1 to M7 are refactorings and must keep this test
 * bit-exact. Run `pixi run ctest --preset dev -L golden` after every step. Never
 * re-record to make a refactoring pass.
 */
#include <gtest/gtest.h>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <utility>
#include <vector>
#include <glm/glm.hpp>

#include "core.h"
#include "in_memory_geometry.h"
#include "newton.h"
#include "pixel_force_torque_calculator.h"
#include "pixel_projected_area.h"
#include "rotatable_mesh_geometry.h"
#include "sentman.h"
#include "shading_algorithm_factory.h"
#include "shading_pipeline.h"

using namespace vat;
using namespace vat::geometry;
using namespace vat::gsi_models;
using namespace vat::loads;
using namespace vat::shading;

namespace {

/** @brief Collects the reference lines; compares against, or records into, the golden file. */
class GoldenStore {
public:
    static GoldenStore& instance() {
        static GoldenStore store;
        return store;
    }

    [[nodiscard]] bool recording() const { return m_recording; }

    /** @brief Runs @p evaluate twice, requires identical output, then compares or records it. */
    void check(const std::string& name, const std::function<std::string()>& evaluate) {
        const std::string first = evaluate();
        const std::string second = evaluate();
        ASSERT_EQ(first, second) << name << " is not reproducible run to run";
        if (m_recording) {
            m_recorded[name] = first;
            return;
        }
        const auto it = m_reference.find(name);
        ASSERT_NE(it, m_reference.end()) << name << " is missing from " << VAT_GOLDEN_FILE;
        EXPECT_EQ(first, it->second) << name;
    }

    /** @brief In record mode, writes the golden file. */
    void write() const {
        if (!m_recording) {
            return;
        }
        // ctest runs every TEST in its own process, so merge into what earlier runs wrote.
        std::map<std::string, std::string> merged = read_file();
        for (const auto& [name, value] : m_recorded) {
            merged[name] = value;
        }
        std::filesystem::create_directories(std::filesystem::path(VAT_GOLDEN_FILE).parent_path());
        std::ofstream out(VAT_GOLDEN_FILE, std::ios::trunc);
        for (const auto& [name, value] : merged) {
            out << name << " | " << value << "\n";
        }
        std::printf("[  GOLDEN  ] recorded %zu cases to %s\n", m_recorded.size(), VAT_GOLDEN_FILE);
    }

private:
    GoldenStore() {
        const char* record = std::getenv("VAT_GOLDEN_RECORD");
        m_recording = record != nullptr && std::string(record) == "1";
        if (m_recording) {
            return;
        }
        m_reference = read_file();
    }

    static std::map<std::string, std::string> read_file() {
        std::map<std::string, std::string> entries;
        std::ifstream in(VAT_GOLDEN_FILE);
        std::string line;
        while (std::getline(in, line)) {
            const auto sep = line.find(" | ");
            if (sep != std::string::npos) {
                entries[line.substr(0, sep)] = line.substr(sep + 3);
            }
        }
        return entries;
    }

    bool m_recording = false;
    std::map<std::string, std::string> m_reference;
    std::map<std::string, std::string> m_recorded;
};

class GoldenEnvironment : public ::testing::Environment {
public:
    void TearDown() override { GoldenStore::instance().write(); }
};
const auto* const golden_environment = ::testing::AddGlobalTestEnvironment(new GoldenEnvironment);

std::uint32_t bits_of(float value) {
    std::uint32_t bits;
    std::memcpy(&bits, &value, sizeof bits);
    return bits;
}

std::uint64_t bits_of(double value) {
    std::uint64_t bits;
    std::memcpy(&bits, &value, sizeof bits);
    return bits;
}

/** @brief FNV-1a over the bit patterns, so the comparison is exact and NaN-safe. */
std::uint64_t fnv1a(const std::vector<float>& values) {
    std::uint64_t hash = 14695981039346656037ull;
    for (const float value : values) {
        std::uint32_t bits = bits_of(value);
        for (int i = 0; i < 4; ++i) {
            hash ^= (bits >> (8 * i)) & 0xffu;
            hash *= 1099511628211ull;
        }
    }
    return hash;
}

std::string hex(std::uint64_t value) {
    char buffer[32];
    std::snprintf(buffer, sizeof buffer, "%llx", static_cast<unsigned long long>(value));
    return buffer;
}

std::string describe(float value) { return hex(bits_of(value)); }
std::string describe(double value) { return hex(bits_of(value)); }
std::string describe(const glm::vec3& v) { return describe(v.x) + " " + describe(v.y) + " " + describe(v.z); }

/** @brief Count plus hash of a float vector (full detail for short vectors). */
std::string describe(const std::vector<float>& values) {
    std::string text = "n=" + std::to_string(values.size()) + " fnv=" + hex(fnv1a(values));
    if (values.size() <= 16) {
        for (const float value : values) {
            text += " " + describe(value);
        }
    }
    return text;
}

std::string geometry_path(const char* relative) {
    return (std::filesystem::path(VAT_TEST_GEOMETRY_DIR) / relative).string();
}

/** @brief A named geometry with a fixed pixel count for the GPU paths. */
struct Fixture {
    std::string name;
    std::unique_ptr<IGeometryShadingData> geometry;
    unsigned int num_pixel;
};

std::vector<Fixture> make_fixtures() {
    std::vector<Fixture> fixtures;

    auto box = std::make_unique<InMemoryGeometry>();
    box->add_box({-0.3f, -0.2f, -0.1f}, {0.5f, 0.4f, 0.3f}, 2);
    fixtures.push_back({"box", std::move(box), 256});

    auto sphere = std::make_unique<InMemoryGeometry>();
    sphere->add_sphere(0.5f, 3);
    fixtures.push_back({"sphere", std::move(sphere), 256});

    // Single mesh with a hinge off the origin: the model matrix carries a translation.
    auto tetrahedron = std::make_unique<RotatableMeshGeometry>(geometry_path("geometries/tetraeder.obj"));
    tetrahedron->turn_mesh_around_axis(0, 0.6f, std::array<float, 3>{0.1f, -0.2f, 0.05f},
                                       std::array<float, 3>{0.3f, 0.5f, 0.8f});
    fixtures.push_back({"rotated_tetrahedron", std::move(tetrahedron), 256});

    // Thirty single-face meshes; two of them articulated.
    auto grouped = std::make_unique<RotatableMeshGeometry>(geometry_path("geometry/geometries/grouped_box.obj"));
    grouped->turn_mesh_around_axis(3, 0.7f, std::array<float, 3>{0.0f, 0.1f, 0.0f},
                                   std::array<float, 3>{0.0f, 0.0f, 1.0f});
    grouped->turn_mesh_around_axis(17, -0.4f, std::array<float, 3>{0.2f, 0.0f, -0.1f},
                                   std::array<float, 3>{1.0f, 1.0f, 0.0f});
    fixtures.push_back({"multi_mesh_rotated", std::move(grouped), 256});

    return fixtures;
}

const std::vector<std::pair<const char*, glm::vec3>>& directions() {
    static const std::vector<std::pair<const char*, glm::vec3>> list{
        {"d0", glm::normalize(glm::vec3(1.0f, 0.3f, -0.2f))},
        {"d1", glm::normalize(glm::vec3(-0.4f, 0.8f, 0.5f))},
        {"d2", glm::vec3(0.0f, 1.0f, 0.0f)}, // camera up vector switches here
        {"d3", glm::normalize(glm::vec3(-0.2f, -0.5f, -1.0f))},
    };
    return list;
}

AeroConditions leo_conditions() { return AeroConditions{1.2482e-11f, 934.0f, 16 * 1.6605390689252e-27f}; }

} // namespace

TEST(GpuGoldenTest, ShadingVisibility) {
    GoldenStore& store = GoldenStore::instance();
    struct Variant {
        const char* name;
        ShadingAlgorithmType type;
        unsigned int msaa;
    };
    const std::vector<Variant> variants{{"binary_msaa1", ShadingAlgorithmType::Binary, 1},
                                        {"binary_msaa4", ShadingAlgorithmType::Binary, 4},
                                        {"cop_msaa1", ShadingAlgorithmType::CoP, 1}};
    for (const Fixture& fixture : make_fixtures()) {
        for (const Variant& variant : variants) {
            ShadingPipeline pipeline(*fixture.geometry, variant.type, fixture.num_pixel, variant.msaa);
            for (const auto& [direction_name, direction] : directions()) {
                store.check("shade/" + fixture.name + "/" + variant.name + "/" + direction_name,
                            [&] { return describe(pipeline.shade(direction)); });
            }
        }
    }
}

TEST(GpuGoldenTest, PixelForceTorque) {
    GoldenStore& store = GoldenStore::instance();
    Newton newton;
    Sentman sentman(1, 0.9f);
    const std::vector<std::pair<const char*, IGSIModel*>> models{{"newton", &newton}, {"sentman", &sentman}};
    const std::vector<std::pair<const char*, FlowRegime>> regimes{{"hypothermal", FlowRegime::Hypothermal},
                                                                  {"hyperthermal", FlowRegime::Hyperthermal}};
    for (const Fixture& fixture : make_fixtures()) {
        for (const auto& [model_name, model] : models) {
            for (const unsigned int msaa : {1u, 4u}) {
                for (const auto& [regime_name, regime] : regimes) {
                    // Hyperthermal only for Sentman (it also loads the leeward side) to keep the run short.
                    if (regime == FlowRegime::Hyperthermal && model != &sentman) {
                        continue;
                    }
                    PixelForceTorqueCalculator calculator(*fixture.geometry, *model, fixture.num_pixel, msaa, false,
                                                          1e-3f, regime);
                    for (const auto& [direction_name, direction] : directions()) {
                        const std::string name = "pixel/" + fixture.name + "/" + model_name + "/msaa" +
                                                 std::to_string(msaa) + "/" + regime_name + "/" + direction_name;
                        store.check(name, [&] {
                            AeroConditions aero = leo_conditions();
                            glm::vec3 torque__Nm(0.0f);
                            glm::vec3 force__N(0.0f);
                            const int status = calculator.calc_aero_torque_force(direction * 7500.0f, 300.0f, aero,
                                                                                 torque__Nm, force__N);
                            return "status=" + std::to_string(status) + " F " + describe(force__N) + " T " +
                                   describe(torque__Nm) + " wet " + describe(calculator.last_wetted_area()) + " proj " +
                                   describe(calculator.last_projected_area());
                        });
                    }
                }
            }
        }
    }
}

TEST(GpuGoldenTest, PixelPressureImage) {
    GoldenStore& store = GoldenStore::instance();
    Sentman sentman(1, 0.9f);
    Newton newton;
    const std::vector<std::pair<const char*, IGSIModel*>> models{{"newton", &newton}, {"sentman", &sentman}};
    for (const Fixture& fixture : make_fixtures()) {
        for (const auto& [model_name, model] : models) {
            for (const unsigned int msaa : {1u, 4u}) {
                PixelForceTorqueCalculator calculator(*fixture.geometry, *model, fixture.num_pixel, msaa, true);
                for (const auto& [direction_name, direction] : directions()) {
                    const std::string name = "pressure/" + fixture.name + "/" + model_name + "/msaa" +
                                             std::to_string(msaa) + "/" + direction_name;
                    store.check(name, [&] {
                        AeroConditions aero = leo_conditions();
                        glm::vec3 torque__Nm(0.0f);
                        glm::vec3 force__N(0.0f);
                        calculator.calc_aero_torque_force(direction * 7500.0f, 300.0f, aero, torque__Nm, force__N);
                        return "F " + describe(force__N) + " T " + describe(torque__Nm) + " image " +
                               describe(calculator.pressure_image());
                    });
                }
            }
        }
    }
}

TEST(GpuGoldenTest, ProjectedArea) {
    GoldenStore& store = GoldenStore::instance();
    for (const Fixture& fixture : make_fixtures()) {
        for (const unsigned int msaa : {1u, 4u}) {
            projected_area::PixelProjectedArea projected_area(*fixture.geometry, fixture.num_pixel, msaa);
            for (const auto& [direction_name, direction] : directions()) {
                store.check("projected_area/" + fixture.name + "/msaa" + std::to_string(msaa) + "/" + direction_name,
                            [&] { return describe(projected_area.compute_projected_area(direction)); });
            }
        }
    }
}
