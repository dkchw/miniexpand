#include "core/config.hpp"
#include "core/nix_export.hpp"
#include "core/process.hpp"
#include "core/resolve.hpp"

#include <nlohmann/json.hpp>

#include <iostream>
#include <string>
#include <vector>

using namespace miniexpand;

namespace {

int failures = 0;

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::cerr << "FAIL [" << __FILE__ << ":" << __LINE__ << "]: " #cond << "\n"; \
        ++failures; \
    } \
} while (0)

void verifyNixRoundtrip(const std::string &value, const std::string &label) {
    auto esc = escapeNixString(value);
    CHECK(esc.ok);
    if (!esc.ok) {
        std::cerr << "escape failed for " << label << ": " << esc.error << "\n";
        return;
    }
    if (!executableExists("nix-instantiate")) {
        return;
    }
    auto parseRes = runProcess({"nix-instantiate", "--parse", "-E", esc.nix}, "", true, true, 5000);
    if (!parseRes.started || parseRes.exitCode != 0) {
        std::cerr << "nix-instantiate --parse failed for " << label
                  << " (started=" << parseRes.started << " rc=" << parseRes.exitCode
                  << " err=" << parseRes.error << " stderr=" << parseRes.stderrData
                  << " nix=" << esc.nix << ")\n";
    }
    CHECK(parseRes.started && parseRes.exitCode == 0);

    auto evalRes = runProcess({"nix-instantiate", "--eval", "--strict", "--json", "-E", esc.nix}, "", true, true, 5000);
    CHECK(evalRes.started && evalRes.exitCode == 0);
    if (evalRes.exitCode == 0) {
        // Parse returned JSON string and compare byte-for-byte with original
        auto back = nlohmann::json::parse(evalRes.stdoutData, nullptr, false);
        CHECK(!back.is_discarded() && back.is_string() && back.get<std::string>() == value);
        if (back.is_string() && back.get<std::string>() != value) {
            std::cerr << "Roundtrip mismatch for " << label << ":\n"
                      << "  nix: " << esc.nix << "\n"
                      << "  got: " << back.get<std::string>() << "\n";
        }
    }
}

void testModuleExports() {
    const char *baseJson = R"JSON({
      "schemaVersion": 1,
      "profiles": {
        "medicine": {
          "enable": true,
          "priority": 80,
          "snippets": {
            ":dka": { "replace": "Diabetic ketoacidosis", "description": "DKA" }
          }
        },
        "german": {
          "enable": true,
          "priority": 60,
          "snippets": {
            ":mfg": { "replace": "Mit freundlichen Grüßen" }
          }
        }
      }
    })JSON";
    auto base = parseBaseConfigJson(baseJson);
    CHECK(base.ok);

    OverridesConfig ov;
    ov.activationToken = "tok";
    ov.revision = 3;
    ov.settings.enabled = false;
    ov.profiles["medicine"].priority = -10;
    ov.profiles["german"].enable = false;
    ov.profiles["medicine"].snippets[":dka"].enable = false;
    ov.profiles["medicine"].snippets[":aki"].replace =
        "Literal ${name}, \"quoted\", C:\\tmp\nSecond line\tindented\r\nTrailing\n";
    ov.profiles["medicine"].snippets[":aki"].enable = true;

    auto snap = resolveSnapshot(base.value, ov, true, true);
    auto ind = exportSnippetNix(snap, "medicine", ":aki", ExportScope::ModuleAttr);
    CHECK(ind.ok);
    CHECK(ind.nix.find("programs.miniexpand.profiles.\"medicine\".snippets.\":aki\" = {") != std::string::npos);
    CHECK(ind.nix.find("\\${name}") != std::string::npos);
    CHECK(ind.nix.find("```") == std::string::npos); // never emit markdown fences

    auto rel = exportSnippetNix(snap, "medicine", ":aki", ExportScope::Relative);
    CHECK(rel.ok);
    CHECK(rel.nix.rfind("profiles.\"medicine\".snippets.\":aki\" = {", 0) == 0);

    auto mod = exportAllChangesNix(snap, ExportScope::Module);
    CHECK(mod.ok);
    CHECK(mod.nix.rfind("{ ... }: {", 0) == 0);
    CHECK(mod.nix.find("mkForce") == std::string::npos);
    CHECK(mod.nix.find("settings.enabled = false;") != std::string::npos);
    CHECK(mod.nix.find("priority = -10;") != std::string::npos);
    CHECK(mod.nix.find("german\".enable = false;") != std::string::npos);
    CHECK(mod.nix.find("\":dka\".enable = false;") != std::string::npos);

    if (executableExists("nix-instantiate")) {
        auto pr = runProcess({"nix-instantiate", "--parse", "-E", mod.nix}, "", true, true, 5000);
        CHECK(pr.started && pr.exitCode == 0);
        if (pr.exitCode != 0) {
            std::cerr << "Module parse failed:\n" << mod.nix << "\n" << pr.stderrData << "\n";
        }
        // Evaluate full exported module and verify round-trip values match exactly
        std::string evalExpr = "(" + mod.nix + ") {}";
        auto ev = runProcess({"nix-instantiate", "--eval", "--strict", "--json", "-E", evalExpr}, "", true, true, 5000);
        CHECK(ev.started && ev.exitCode == 0);
        if (ev.exitCode == 0) {
            auto doc = nlohmann::json::parse(ev.stdoutData, nullptr, false);
            CHECK(!doc.is_discarded() && doc.is_object());
            if (!doc.is_discarded() && doc.is_object()) {
                const auto &root = doc["programs"]["miniexpand"];
                CHECK(root["settings"]["enabled"] == false);
                CHECK(root["profiles"]["medicine"]["priority"] == -10);
                CHECK(root["profiles"]["german"]["enable"] == false);
                CHECK(root["profiles"]["medicine"]["snippets"][":dka"]["enable"] == false);
                CHECK(root["profiles"]["medicine"]["snippets"][":aki"]["replace"] ==
                      "Literal ${name}, \"quoted\", C:\\tmp\nSecond line\tindented\r\nTrailing\n");
            }
        }
    }
}

void testControlRejection() {
    auto bad = escapeNixString(std::string("abc\x01" "def", 7));
    CHECK(!bad.ok);
    auto badNul = escapeNixString(std::string("abc\0def", 7));
    CHECK(!badNul.ok);
    auto badUtf8 = escapeNixString(std::string("\xFF\xFE", 2));
    CHECK(!badUtf8.ok);
}

} // namespace

int main() {
    verifyNixRoundtrip("plain text", "plain");
    verifyNixRoundtrip("", "empty");
    verifyNixRoundtrip("Literal ${name}, \"quoted\", C:\\tmp\nSecond line\n", "escaping");
    verifyNixRoundtrip("Already escaped \\${var} and $plain and $${double}", "interpolation");
    verifyNixRoundtrip("Mit freundlichen Grüßen\nTiếng Việt: Đặng\n日本語 🩺", "unicode");
    verifyNixRoundtrip("  leading\tand\r\ntrailing  \n\n", "whitespace");
    verifyNixRoundtrip(":special/key\"\\${x}", "trigger-like");

    testModuleExports();
    testControlRejection();

    if (failures > 0) {
        std::cerr << failures << " Nix export test assertion(s) failed.\n";
        return 1;
    }
    std::cout << "All Nix export tests passed.\n";
    return 0;
}
