#include "core/config.hpp"
#include "core/matcher.hpp"
#include "core/resolve.hpp"
#include "core/state.hpp"
#include "core/unicode.hpp"

#include <cassert>
#include <filesystem>
#include <iostream>
#include <string>

using namespace miniexpand;

namespace {

int failures = 0;

#define CHECK(cond) do { \
    if (!(cond)) { \
        std::cerr << "FAIL [" << __FILE__ << ":" << __LINE__ << "]: " #cond << "\n"; \
        ++failures; \
    } \
} while (0)

const char *kSampleConfig = R"JSON({
  "schemaVersion": 1,
  "settings": {
    "enabled": true,
    "expansionMode": "explicit",
    "confirmKey": "Tab",
    "inlineSearchKey": "Control+semicolon",
    "caseSensitive": true,
    "disableDuringComposition": true,
    "disableInPasswordFields": true
  },
  "runtime": {
    "enable": true,
    "persistAcrossReboot": true,
    "resetOnHomeManagerSwitch": true,
    "warnOnUncommittedChanges": true
  },
  "lookup": {
    "backend": "rofi",
    "showDisabled": false,
    "showShadowed": true,
    "showPreview": true
  },
  "profiles": {
    "global": {
      "enable": true,
      "priority": 100,
      "snippets": {
        ":ae": { "replace": "ä" },
        ":dka": { "replace": "Global DKA" }
      }
    },
    "medicine": {
      "enable": true,
      "priority": 80,
      "snippets": {
        ":pt": { "replace": "Patient" },
        ":dka": { "replace": "Diabetic ketoacidosis", "description": "DKA", "tags": ["endocrinology"] },
        ":dka2": { "replace": "DKA Stage 2" },
        ":old": { "enable": false, "replace": "Old template" }
      }
    },
    "laboratory": {
      "enable": false,
      "priority": 40,
      "snippets": {
        ":pt": { "replace": "Prothrombin time" }
      }
    },
    "alpha": {
      "enable": true,
      "priority": 50,
      "snippets": {
        ":tie": { "replace": "from-alpha" }
      }
    },
    "beta": {
      "enable": true,
      "priority": 50,
      "snippets": {
        ":tie": { "replace": "from-beta" }
      }
    }
  },
  "presets": {
    "clinical": { "profiles": ["global", "medicine"] },
    "lab": { "profiles": ["global", "laboratory"] }
  }
})JSON";

void testUnicodeAndValidation() {
    CHECK(isValidUtf8("hello äöüß tiếng Việt 日本語 🩺"));
    CHECK(!isValidUtf8(std::string("\xC0\xAF", 2))); // overlong
    CHECK(!isValidUtf8(std::string("\xED\xA0\x80", 3))); // surrogate
    CHECK(!isValidUtf8(std::string("\xF4\x90\x80\x80", 4))); // > U+10FFFF
    CHECK(!isValidUtf8(std::string("\xE2\x82", 2))); // truncated

    CHECK(utf8CodepointCount("e\xCC\x81") == 2); // decomposed é = 2 codepoints
    CHECK(utf8CodepointCount("é") == 1);
    CHECK(utf8CodepointCount("🩺") == 1);

    CHECK(hasForbiddenControlChars(std::string("a\nb", 3), false));
    CHECK(!hasForbiddenControlChars(std::string("a\nb\rc\td", 7), true));
    CHECK(hasForbiddenControlChars(std::string("a\x00b", 3), true));
    CHECK(hasForbiddenControlChars(std::string("a\x1B" "b", 3), true));
    CHECK(hasForbiddenControlChars(std::string("a\x7F" "b", 3), true));

    CHECK(isValidAsciiId("medicine_1-A"));
    CHECK(!isValidAsciiId(""));
    CHECK(!isValidAsciiId("bad.id"));
    CHECK(!isValidAsciiId("bad space"));

    auto foldedSharp = foldCaseUnicode("Straße");
    CHECK(foldedSharp.has_value() && *foldedSharp == "strasse");
    auto foldedUmlaut = foldCaseUnicode("ÄÖÜ");
    CHECK(foldedUmlaut.has_value() && *foldedUmlaut == "äöü");
    auto foldedVi = foldCaseUnicode("ĐƯỜNG");
    CHECK(foldedVi.has_value() && *foldedVi == "đường");
}

void testConfigParsingAndValidation() {
    auto okRes = parseBaseConfigJson(kSampleConfig);
    CHECK(okRes.ok);
    CHECK(okRes.value.profiles.size() == 5);
    CHECK(okRes.value.presets.size() == 2);

    // Reject duplicate keys in profile snippets
    const char *dupJson = R"JSON({
      "schemaVersion": 1,
      "profiles": {
        "p": { "snippets": { ":a": {"replace": "1"}, ":a": {"replace": "2"} } }
      }
    })JSON";
    CHECK(!parseBaseConfigJson(dupJson).ok);

    // Reject safety flags set to false
    const char *unsafeComp = R"JSON({
      "schemaVersion": 1,
      "settings": { "disableDuringComposition": false }
    })JSON";
    CHECK(!parseBaseConfigJson(unsafeComp).ok);

    const char *unsafePwd = R"JSON({
      "schemaVersion": 1,
      "settings": { "disableInPasswordFields": false }
    })JSON";
    CHECK(!parseBaseConfigJson(unsafePwd).ok);

    const char *unsafeReset = R"JSON({
      "schemaVersion": 1,
      "runtime": { "resetOnHomeManagerSwitch": false }
    })JSON";
    CHECK(!parseBaseConfigJson(unsafeReset).ok);

    // Reject unknown preset profile
    const char *badPreset = R"JSON({
      "schemaVersion": 1,
      "profiles": { "a": {} },
      "presets": { "x": { "profiles": ["missing"] } }
    })JSON";
    CHECK(!parseBaseConfigJson(badPreset).ok);

    // Reject empty trigger and control char trigger
    const char *emptyTrig = R"JSON({
      "schemaVersion": 1,
      "profiles": { "a": { "snippets": { "": { "replace": "x" } } } }
    })JSON";
    CHECK(!parseBaseConfigJson(emptyTrig).ok);

    // Reject case-insensitive collision within profile
    const char *ciCollision = R"JSON({
      "schemaVersion": 1,
      "settings": { "caseSensitive": false },
      "profiles": { "a": { "snippets": { ":Ab": { "replace": "1" }, ":aB": { "replace": "2" } } } }
    })JSON";
    CHECK(!parseBaseConfigJson(ciCollision).ok);
}

void testResolutionAndPriorities() {
    auto base = parseBaseConfigJson(kSampleConfig);
    CHECK(base.ok);

    OverridesConfig ov;
    auto snap0 = resolveSnapshot(base.value, ov, true, true);
    CHECK(snap0.pendingChangeCount == 0);
    // global (100) shadows medicine (80) on :dka
    auto *dka = snap0.findActiveByTrigger(":dka");
    CHECK(dka && dka->profileId == "global" && dka->replace == "Global DKA");
    // Tie break: alpha < beta bytewise
    auto *tie = snap0.findActiveByTrigger(":tie");
    CHECK(tie && tie->profileId == "alpha");
    CHECK(!snap0.conflicts.empty());
    // Disabled profile excluded
    auto *pt = snap0.findActiveByTrigger(":pt");
    CHECK(pt && pt->profileId == "medicine" && pt->replace == "Patient");

    // Raise laboratory priority above medicine and enable it
    ov.activationToken = "tok1";
    ov.profiles["laboratory"].enable = true;
    ov.profiles["laboratory"].priority = 90;
    auto snap1 = resolveSnapshot(base.value, ov, true, true);
    pt = snap1.findActiveByTrigger(":pt");
    CHECK(pt && pt->profileId == "laboratory" && pt->replace == "Prothrombin time");
    CHECK(snap1.pendingChangeCount == 2);

    // Disable laboratory's :pt -> medicine wins again!
    ov.profiles["laboratory"].snippets[":pt"].enable = false;
    auto snap2 = resolveSnapshot(base.value, ov, true, true);
    pt = snap2.findActiveByTrigger(":pt");
    CHECK(pt && pt->profileId == "medicine" && pt->replace == "Patient");

    // Disable global's :dka -> medicine's :dka wins
    ov.profiles["global"].snippets[":dka"].enable = false;
    auto snap3 = resolveSnapshot(base.value, ov, true, true);
    dka = snap3.findActiveByTrigger(":dka");
    CHECK(dka && dka->profileId == "medicine" && dka->replace == "Diabetic ketoacidosis");

    // Global pause preserves lookup winner
    ov.settings.enabled = false;
    auto snap4 = resolveSnapshot(base.value, ov, true, true);
    CHECK(!snap4.effectiveEnabled);
    CHECK(snap4.findActiveByTrigger(":dka") != nullptr);

    // Temporary upsert replaces only same identity
    ov.profiles["medicine"].snippets[":dka"].replace = "Temp DKA";
    ov.profiles["medicine"].snippets[":dka"].enable = true;
    auto snap5 = resolveSnapshot(base.value, ov, true, true);
    dka = snap5.findActiveByTrigger(":dka");
    CHECK(dka && dka->profileId == "medicine" && dka->replace == "Temp DKA" && dka->isTemporary);
    auto *origGlobalDka = snap5.findByIdentity("global", ":dka");
    CHECK(origGlobalDka && origGlobalDka->replace == "Global DKA" && !origGlobalDka->isTemporary);

    // Fail-closed on invalid overrides
    auto snapInvalid = resolveSnapshot(base.value, ov, true, false, {"bad overrides"});
    CHECK(snapInvalid.pendingChangeCount == 0);
    CHECK(snapInvalid.effectiveEnabled == true);
    CHECK(snapInvalid.findActiveByTrigger(":dka")->profileId == "global");

    // Token mismatch & unknown profile rejected
    CHECK(validateOverridesAgainstBase(base.value, ov, std::optional<std::string>("different")).has_value());
    OverridesConfig unknownProf;
    unknownProf.activationToken = "t";
    unknownProf.profiles["nope"].enable = false;
    CHECK(validateOverridesAgainstBase(base.value, unknownProf, std::nullopt).has_value());

    // Nonexistent toggle target rejected
    OverridesConfig badToggle;
    badToggle.activationToken = "t";
    badToggle.profiles["medicine"].snippets[":doesnotexist"].enable = false;
    CHECK(validateOverridesAgainstBase(base.value, badToggle, std::nullopt).has_value());
}

void testMatcherLongestAndUnicode() {
    auto base = parseBaseConfigJson(kSampleConfig);
    CHECK(base.ok);
    auto snap = std::make_shared<ResolvedSnapshot>(resolveSnapshot(base.value, {}, true, true));
    Matcher matcher(snap);

    auto m1 = matcher.matchSuffix("note :dka2");
    CHECK(m1.has_value() && m1->snippet->trigger == ":dka2" && m1->matchedOriginalCodepoints == 5);
    auto m2 = matcher.matchSuffix("note :dka");
    CHECK(m2.has_value() && m2->snippet->trigger == ":dka" && m2->matchedOriginalCodepoints == 4);
    CHECK(!matcher.matchSuffix("note :dka ").has_value());

    // Case-insensitive Unicode folding with ß -> ss (1 codepoint vs 2 codepoints!)
    const char *ciConfig = R"JSON({
      "schemaVersion": 1,
      "settings": { "caseSensitive": false },
      "profiles": {
        "de": {
          "enable": true,
          "priority": 10,
          "snippets": {
            ":strasse": { "replace": "Hauptstraße" },
            "äbc": { "replace": "Umlaut" }
          }
        }
      }
    })JSON";
    auto ciBase = parseBaseConfigJson(ciConfig);
    CHECK(ciBase.ok);
    auto ciSnap = std::make_shared<ResolvedSnapshot>(resolveSnapshot(ciBase.value, {}, true, true));
    Matcher ciMatcher(ciSnap);
    auto sharpHit = ciMatcher.matchSuffix("go :straße");
    CHECK(sharpHit.has_value());
    CHECK(sharpHit->snippet->replace == "Hauptstraße");
    CHECK(sharpHit->matchedOriginalCodepoints == 7); // ":", "s", "t", "r", "a", "ß", "e"
    auto umlautHit = ciMatcher.matchSuffix("x ÄBC");
    CHECK(umlautHit.has_value() && umlautHit->matchedOriginalCodepoints == 3);
    // Boundary check in automatic mode blocks mid-word alnum trigger
    CHECK(!ciMatcher.matchSuffix("xÄBC", true).has_value());
}

void testReorderDeterministic() {
    auto base = parseBaseConfigJson(kSampleConfig);
    auto snap = resolveSnapshot(base.value, {}, true, true);
    auto reordered = computeReorderedPriorities({"laboratory", "beta", "alpha", "medicine", "global"}, snap.profiles);
    CHECK(reordered["laboratory"] > reordered["beta"]);
    CHECK(reordered["beta"] > reordered["alpha"]);
    CHECK(reordered["alpha"] > reordered["medicine"]);
    CHECK(reordered["medicine"] > reordered["global"]);
}

} // namespace

int main() {
    testUnicodeAndValidation();
    testConfigParsingAndValidation();
    testResolutionAndPriorities();
    testMatcherLongestAndUnicode();
    testReorderDeterministic();

    if (failures > 0) {
        std::cerr << failures << " test assertion(s) failed.\n";
        return 1;
    }
    std::cout << "All core unit tests passed.\n";
    return 0;
}
