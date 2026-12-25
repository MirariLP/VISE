#include "xml_patch_engine.hpp"

#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

namespace {

int g_passes = 0;
int g_failures = 0;

void check(bool cond, const char* msg) {
    if (cond) {
        ++g_passes;
    } else {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        ++g_failures;
    }
}

bool parse_doc(std::string_view json,
               std::string_view source,
               vise_vfs::xml_patch::PatchDocument& out,
               std::string& error) {
    return vise_vfs::xml_patch::parse_patch_document(json, source, out, error);
}

vise_vfs::xml_patch::ApplyResult apply_one(std::string_view xml, const vise_vfs::xml_patch::PatchDocument& doc) {
    std::vector<vise_vfs::xml_patch::PatchDocument> docs;
    docs.push_back(doc);
    return vise_vfs::xml_patch::apply_patches(xml, docs);
}

void test_sort_order() {
    std::string error;
    vise_vfs::xml_patch::PatchDocument late;
    vise_vfs::xml_patch::PatchDocument early_name;
    vise_vfs::xml_patch::PatchDocument early_src;
    vise_vfs::xml_patch::PatchDocument first;
    const char* body_late =
        R"({"schema":"vise.xml_patch.v1","mod":"m","priority":10,"target":"common:/data/handling.meta","ops":[]})";
    const char* body_name =
        R"({"schema":"vise.xml_patch.v1","mod":"a","priority":10,"target":"common:/data/handling.meta","ops":[]})";
    const char* body_low =
        R"({"schema":"vise.xml_patch.v1","mod":"z","priority":2,"target":"common:/data/handling.meta","ops":[]})";
    check(parse_doc(body_late, "b.json", late, error), "parse late sort doc");
    check(parse_doc(body_late, "a.json", early_src, error), "parse source tie doc");
    check(parse_doc(body_name, "z.json", early_name, error), "parse name tie doc");
    check(parse_doc(body_low, "z.json", first, error), "parse low priority doc");
    std::vector<vise_vfs::xml_patch::PatchDocument> docs{late, early_name, early_src, first};
    vise_vfs::xml_patch::sort_patches(docs);
    check(docs.size() == 4u, "sort keeps four docs");
    check(docs[0].mod == "z" && docs[0].priority == 2, "lowest priority first");
    check(docs[1].mod == "a" && docs[1].priority == 10, "mod name breaks priority tie");
    check(docs[2].source_path == "a.json" && docs[2].mod == "m", "source path breaks mod tie");
    check(docs[3].source_path == "b.json" && docs[3].mod == "m", "later source path last");
}

void test_scale_stack_and_exact_names() {
    const char* xml =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\r\n"
        "<!-- keep & me -->\r\n"
        "<CHandlingDataMgr>\r\n"
        "  <HandlingData>\r\n"
        "    <Item type=\"CHandlingData\">\r\n"
        "      <handlingName>SUPER_COQUETTE</handlingName>\r\n"
        "      <fInitialDriveMaxFlatVel value=\"50\" />\r\n"
        "    </Item>\r\n"
        "    <Item type=\"CHandlingData\">\r\n"
        "      <handlingName>COQUETTE2</handlingName>\r\n"
        "      <fInitialDriveMaxFlatVel value=\"50\" />\r\n"
        "      <fMass value=\"999\" />\r\n"
        "    </Item>\r\n"
        "    <Item type=\"CHandlingData\">\r\n"
        "      <handlingName>COQUETTE</handlingName>\r\n"
        "      <Item>inner</Item>\r\n"
        "      <fInitialDriveMaxFlatVel value=\"100\" />\r\n"
        "      <fMass value=\"1000.0\" />\r\n"
        "      <fMassExtra value=\"5\" />\r\n"
        "      <fTractionCurveMax value=\"1.0\" />\r\n"
        "      <label>outer</label>\r\n"
        "    </Item>\r\n"
        "  </HandlingData>\r\n"
        "</CHandlingDataMgr>\r\n";

    const char* slow =
        R"({
            "schema":"vise.xml_patch.v1",
            "mod":"zebra-tune",
            "priority":20,
            "target":"COMMON:\\data\\handling.meta",
            "ops":[
              {"op":"scale_attr","path":"CHandlingDataMgr/HandlingData/Item[handlingName=COQUETTE]/fInitialDriveMaxFlatVel","attr":"value","factor":1.2,"min":10.0,"max":350.0},
              {"op":"set_text","path":"CHandlingDataMgr/HandlingData/Item[handlingName=COQUETTE]/label","value":"two"}
            ]
        })";
    const char* fast =
        R"({
            "schema":"vise.xml_patch.v1",
            "mod":"alpha-tune",
            "priority":10,
            "target":"common:/data/handling.meta",
            "ops":[
              {"op":"scale_attr","path":"CHandlingDataMgr/HandlingData/Item[handlingName=COQUETTE]/fInitialDriveMaxFlatVel","attr":"value","factor":1.1,"min":10.0,"max":350.0},
              {"op":"set_attr","path":"CHandlingDataMgr/HandlingData/Item[handlingName=COQUETTE]/fMass","attr":"value","value":"1450.0"},
              {"op":"add_attr","path":"CHandlingDataMgr/HandlingData/Item[handlingName=COQUETTE]/fTractionCurveMax","attr":"value","delta":0.25,"min":0.1,"max":5.0},
              {"op":"set_text","path":"CHandlingDataMgr/HandlingData/Item[handlingName=COQUETTE]/label","value":"one"},
              {"op":"set_attr","path":"CHandlingDataMgr/HandlingData/Item[handlingName=COQUETTE]/fMass","attr":"note","value":"say \"hi\" & <"}
            ]
        })";
    std::string error;
    vise_vfs::xml_patch::PatchDocument a;
    vise_vfs::xml_patch::PatchDocument b;
    check(parse_doc(slow, "zebra.json", b, error), "parse zebra tune");
    check(parse_doc(fast, "alpha.json", a, error), "parse alpha tune");
    check(a.target == "common:/data/handling.meta", "target normalized");
    std::vector<vise_vfs::xml_patch::PatchDocument> docs{b, a};
    const auto applied = vise_vfs::xml_patch::apply_patches(xml, docs);
    check(applied.ok, "stacked handling apply ok");
    check(applied.xml.find("<?xml version=\"1.0\" encoding=\"UTF-8\"?>") != std::string::npos, "xml declaration preserved");
    check(applied.xml.find("<!-- keep & me -->") != std::string::npos, "comment preserved raw");
    check(applied.xml.find("\r\n") != std::string::npos, "crlf preserved");
    check(applied.xml.find("value=\"132\"") != std::string::npos, "stacked 1.1x then 1.2x is 132");
    std::size_t scale_conflicts = 0u;
    for (const auto& conflict : applied.report.conflicts) {
        if (conflict.detail == "scale_attr" || conflict.detail == "add_attr" || conflict.field.find("fInitial") != std::string::npos) {
            ++scale_conflicts;
        }
    }
    check(scale_conflicts == 0u, "scale ops do not conflict");
    check(applied.xml.find("value=\"1450.0\"") != std::string::npos, "set_attr replaces mass");
    check(applied.xml.find("value=\"1.25\"") != std::string::npos, "add_attr adds delta");
    check(applied.xml.find(">two<") != std::string::npos, "later set_text wins");
    check(applied.xml.find(">one<") == std::string::npos, "earlier set_text overwritten");
    check(applied.report.conflicts.size() == 1u, "set_text conflict recorded once");
    if (!applied.report.conflicts.empty()) {
        check(applied.report.conflicts[0].mod_a == "alpha-tune", "earlier mod recorded");
        check(applied.report.conflicts[0].mod_b == "zebra-tune", "later mod recorded");
        check(applied.report.conflicts[0].field == "#text", "conflict field is text");
    }
    check(applied.xml.find("say &quot;hi&quot; &amp; &lt;") != std::string::npos, "attribute entities escaped");
    check(applied.xml.find("value=\"50\"") != std::string::npos, "unrelated handling entries stay");
    check(applied.xml.find("value=\"999\"") != std::string::npos, "COQUETTE2 mass not treated as COQUETTE");
    check(applied.xml.find("fMassExtra value=\"5\"") != std::string::npos, "fMass does not match fMassExtra");
    check(applied.xml.find(">inner<") != std::string::npos, "nested Item stays open until its own end tag");
    check(applied.xml.find("<label>two</label>") != std::string::npos, "outer label still addressable");
    const std::string summary = vise_vfs::xml_patch::format_report_summary(applied.report);
    check(summary.find("conflicts=1") != std::string::npos, "summary counts conflicts");
    check(summary.find("alpha-tune vs zebra-tune") != std::string::npos, "summary names both mods");
}

void test_clamp_and_entities() {
    const char* xml = "<Root><Vel value=\"100\" /><Name>old</Name></Root>";
    const char* json =
        R"({
            "schema":"vise.xml_patch.v1",
            "mod":"clamp",
            "priority":1,
            "target":"common:/data/handling.meta",
            "ops":[
              {"op":"scale_attr","path":"Root/Vel","attr":"value","factor":1.5,"min":10.0,"max":120.0},
              {"op":"set_text","path":"Root/Name","value":"A & B < C \"D\""}
            ]
        })";
    std::string error;
    vise_vfs::xml_patch::PatchDocument doc;
    check(parse_doc(json, "clamp.json", doc, error), "parse clamp doc");
    const auto applied = apply_one(xml, doc);
    check(applied.ok, "clamp apply ok");
    check(applied.xml.find("value=\"120\"") != std::string::npos, "scale clamps at max");
    check(applied.xml.find("A &amp; B &lt; C \"D\"") != std::string::npos, "text entities escaped");
    check(applied.report.conflicts.empty(), "single mod scale has no conflict");
}

void test_bitsets() {
    const char* xml =
        "<WitnessInformation>"
        "<Flags hex=\"1\">08000000</Flags>"
        "<FlagsEx hex=\"1\">01000000</FlagsEx>"
        "<Pref>0x00000001</Pref>"
        "<Dec>8</Dec>"
        "<Other hex=\"1\">08000000</Other>"
        "<Split hex=\"1\">00000000</Split>"
        "</WitnessInformation>";
    const char* low =
        R"({
            "schema":"vise.xml_patch.v1","mod":"bit-a","priority":1,
            "target":"common:/data/witness.xml",
            "ops":[
              {"op":"bitset_set","path":"WitnessInformation/Flags","mask":"0x00000010","attr":""},
              {"op":"bitset_set","path":"WitnessInformation/Pref","mask":"0x10"},
              {"op":"bitset_set","path":"WitnessInformation/Dec","mask":"0x1"},
              {"op":"bitset_set","path":"WitnessInformation/Other","mask":"0x00000008"},
              {"op":"bitset_set","path":"WitnessInformation/Split","mask":"0x02"},
              {"op":"bitset_clear","path":"WitnessInformation/FlagsEx","mask":"0x1"}
            ]
        })";
    const char* high =
        R"({
            "schema":"vise.xml_patch.v1","mod":"bit-b","priority":2,
            "target":"common:/data/witness.xml",
            "ops":[
              {"op":"bitset_clear","path":"WitnessInformation/Other","mask":"0x00000008"},
              {"op":"bitset_set","path":"WitnessInformation/Split","mask":"0x04"}
            ]
        })";
    std::string error;
    vise_vfs::xml_patch::PatchDocument a;
    vise_vfs::xml_patch::PatchDocument b;
    check(parse_doc(low, "a.json", a, error), "parse bitset a");
    check(parse_doc(high, "b.json", b, error), "parse bitset b");
    std::vector<vise_vfs::xml_patch::PatchDocument> docs{b, a};
    const auto applied = vise_vfs::xml_patch::apply_patches(xml, docs);
    check(applied.ok, "bitset apply ok");
    check(applied.xml.find("<Flags hex=\"1\">08000010</Flags>") != std::string::npos, "rage hex width and case preserved");
    check(applied.xml.find("<FlagsEx hex=\"1\">01000000</FlagsEx>") != std::string::npos, "Flags does not match FlagsEx");
    check(applied.xml.find("<Pref>0x00000011</Pref>") != std::string::npos, "0x prefix and width preserved");
    check(applied.xml.find("<Dec>9</Dec>") != std::string::npos, "decimal flags stay decimal");
    check(applied.xml.find("<Other hex=\"1\">08000000</Other>") != std::string::npos, "cleared bit removed from hex flags");
    check(applied.xml.find("<Split hex=\"1\">00000006</Split>") != std::string::npos, "disjoint bits compose");
    std::size_t bit_conflicts = 0u;
    for (const auto& conflict : applied.report.conflicts) {
        if (conflict.detail == "bitset overlap") {
            ++bit_conflicts;
            check(conflict.mod_a == "bit-a" && conflict.mod_b == "bit-b", "bitset conflict mods");
            check(conflict.path.find("Other") != std::string::npos, "bitset conflict path");
        }
    }
    check(bit_conflicts == 1u, "only the overlapping bit is a conflict");
}

void test_append_remove_upsert() {
    const char* xml =
        "<SMandatoryPacksData>\n"
        "  <Paths>\n"
        "    <Item>dlcpacks:/keep/</Item>\n"
        "    <Item id=\"x\">dlcpacks:/unwanted/</Item>\n"
        "    <Item id=\"drop\">dlcpacks:/other/</Item>\n"
        "  </Paths>\n"
        "</SMandatoryPacksData>\n";
    const char* json =
        R"({
            "schema":"vise.xml_patch.v1","mod":"packs","priority":3,
            "target":"common:/data/levels/americas/dlclist.xml",
            "ops":[
              {"op":"append_child","path":"SMandatoryPacksData/Paths","xml":"<Item>dlcpacks:/my_custom_pack/</Item>","dedupe_text":"dlcpacks:/my_custom_pack/"},
              {"op":"append_child","path":"SMandatoryPacksData/Paths","xml":"<Item>dlcpacks:/my_custom_pack/</Item>","dedupe_text":"dlcpacks:/my_custom_pack/"},
              {"op":"remove_node","path":"SMandatoryPacksData/Paths/Item[text()=dlcpacks:/unwanted/]"},
              {"op":"remove_node","path":"SMandatoryPacksData/Paths/Item[@id=drop]"}
            ]
        })";
    std::string error;
    vise_vfs::xml_patch::PatchDocument doc;
    check(parse_doc(json, "packs.json", doc, error), "parse pack patch");
    const auto applied = apply_one(xml, doc);
    check(applied.ok, "pack apply ok");
    const auto first = applied.xml.find("dlcpacks:/my_custom_pack/");
    const auto second = applied.xml.find("dlcpacks:/my_custom_pack/", first == std::string::npos ? 0u : first + 1u);
    check(first != std::string::npos && second == std::string::npos, "dedupe_text append is idempotent");
    check(applied.xml.find("dlcpacks:/unwanted/") == std::string::npos, "text() predicate removed the node");
    check(applied.xml.find("dlcpacks:/other/") == std::string::npos, "attribute predicate removed the node");
    check(applied.xml.find("dlcpacks:/keep/") != std::string::npos, "unmatched sibling kept");
    check(applied.report.skipped_ops >= 1u, "duplicate append skipped");

    const char* handling = "<CHandlingDataMgr><HandlingData></HandlingData></CHandlingDataMgr>";
    const char* upsert =
        R"({
            "schema":"vise.xml_patch.v1","mod":"addon","priority":1,
            "target":"common:/data/handling.meta",
            "ops":[
              {"op":"upsert_item","path":"CHandlingDataMgr/HandlingData","match_child":"handlingName","match_value":"MY_ADDON_CAR",
               "xml":"<Item type='CHandlingData'><handlingName>MY_ADDON_CAR</handlingName><fMass value='1300.0' /></Item>"},
              {"op":"upsert_item","path":"CHandlingDataMgr/HandlingData","match_child":"handlingName","match_value":"MY_ADDON_CAR",
               "xml":"<Item type='CHandlingData'><handlingName>MY_ADDON_CAR</handlingName><fMass value='1400.0' /></Item>"}
            ]
        })";
    vise_vfs::xml_patch::PatchDocument up;
    check(parse_doc(upsert, "up.json", up, error), "parse upsert");
    const auto updated = apply_one(handling, up);
    check(updated.ok, "upsert apply ok");
    const auto car = updated.xml.find("MY_ADDON_CAR");
    const auto car2 = updated.xml.find("MY_ADDON_CAR", car == std::string::npos ? 0u : car + 1u);
    check(car != std::string::npos && car2 == std::string::npos, "upsert does not duplicate an existing item");
    check(updated.xml.find("value=\"1400.0\"") != std::string::npos || updated.xml.find("value='1400.0'") != std::string::npos,
          "upsert replaces the matched item");
    check(updated.xml.find("1300.0") == std::string::npos, "previous upsert body was replaced");
}

void test_rejections() {
    std::string error;
    vise_vfs::xml_patch::PatchDocument doc;
    check(!parse_doc("{", "bad.json", doc, error), "truncated json rejected");
    check(error.find("JSON") != std::string::npos, "json errors are labeled");
    check(!parse_doc(
              R"({"schema":"nope","mod":"m","priority":1,"target":"common:/data/a.xml","ops":[]})",
              "bad.json",
              doc,
              error),
          "wrong schema rejected");
    check(error.find("schema") != std::string::npos, "schema error mentions schema");
    check(!parse_doc(
              R"({"schema":"vise.xml_patch.v1","mod":"m","priority":1,"target":"common:/../evil.xml","ops":[]})",
              "bad.json",
              doc,
              error),
          "traversal target rejected");
    check(error.find("target") != std::string::npos, "target error mentions target");

    const char* good =
        R"({"schema":"vise.xml_patch.v1","mod":"m","priority":1,"target":"common:/data/a.xml","ops":[{"op":"set_text","path":"Root/A","value":"1"}]})";
    check(parse_doc(good, "ok.json", doc, error), "control doc parses");
    auto broken = apply_one("<Root><A></Root>", doc);
    check(!broken.ok, "mismatched xml rejected");
    check(!broken.report.errors.empty() && broken.report.errors[0].find("XML") != std::string::npos, "xml error labeled");
    auto unclosed = apply_one("<Root><A>", doc);
    check(!unclosed.ok && !unclosed.report.errors.empty(), "unclosed xml rejected");
    check(unclosed.report.errors[0].find("unclosed") != std::string::npos, "unclosed error is explicit");

    const char* miss =
        R"({"schema":"vise.xml_patch.v1","mod":"m","priority":1,"target":"common:/data/handling.meta","ops":[{"op":"set_attr","path":"CHandlingDataMgr/HandlingData/Item[handlingName=COQUETTE]/fMass","attr":"value","value":"1"}]})";
    check(parse_doc(miss, "miss.json", doc, error), "parse non-matching selector");
    const char* neighbors =
        "<CHandlingDataMgr><HandlingData>"
        "<Item><handlingName>COQUETTE2</handlingName><fMass value=\"999\" /></Item>"
        "<Item><handlingName>SUPER_COQUETTE</handlingName><fMass value=\"888\" /></Item>"
        "</HandlingData></CHandlingDataMgr>";
    auto missed = apply_one(neighbors, doc);
    check(missed.ok, "missing selector is not a hard failure");
    check(!missed.report.missing_targets.empty(), "missing selector recorded");
    check(missed.xml.find("value=\"999\"") != std::string::npos, "COQUETTE does not match COQUETTE2");
    check(missed.xml.find("value=\"888\"") != std::string::npos, "COQUETTE does not match SUPER_COQUETTE");

    const char* poison =
        R"({"schema":"vise.xml_patch.v1","mod":"m","priority":1,"target":"common:/data/handling.meta","ops":[{"op":"scale_attr","path":"Root/A","attr":"value","factor":1.1},{"op":"scale_attr","path":"Root/B","attr":"value","factor":2.0},{"op":"add_attr","path":"Root/C","attr":"value","delta":1.0}]})";
    check(parse_doc(poison, "poison.json", doc, error), "parse non-finite doc");
    auto poisoned = apply_one("<Root><A value=\"NaN\" /><B value=\"Inf\" /><C value=\"1e999\" /><D value=\"4\" /></Root>", doc);
    check(poisoned.xml.find("value=\"NaN\"") != std::string::npos, "NaN left unchanged");
    check(poisoned.xml.find("value=\"Inf\"") != std::string::npos, "Inf left unchanged");
    check(poisoned.xml.find("value=\"1e999\"") != std::string::npos, "overflow magnitude left unchanged");
    check(poisoned.report.warnings.size() >= 3u, "non-numeric values warn");
    check(poisoned.report.errors.empty(), "non-numeric values do not abort the document");

    std::string deep = "<Root>";
    for (int i = 0; i < 200; ++i) {
        deep += "<n>";
    }
    deep += "x";
    for (int i = 0; i < 200; ++i) {
        deep += "</n>";
    }
    deep += "</Root>";
    auto nested = apply_one(deep, doc);
    check(!nested.ok, "deep xml rejected");
    check(!nested.report.errors.empty() && nested.report.errors[0].find("nesting") != std::string::npos,
          "deep xml names the nesting limit");
}

void test_index_and_second_remove_conflict() {
    const char* xml = "<Paths><Item>a</Item><Other/>"
                      "<Item>b</Item></Paths>";
    const char* json =
        R"({"schema":"vise.xml_patch.v1","mod":"idx","priority":1,"target":"common:/data/a.xml","ops":[{"op":"set_text","path":"Paths/Item[1]","value":"B"}]})";
    std::string error;
    vise_vfs::xml_patch::PatchDocument doc;
    check(parse_doc(json, "idx.json", doc, error), "parse index patch");
    auto applied = apply_one(xml, doc);
    check(applied.ok, "index apply ok");
    check(applied.xml.find("<Item>a</Item>") != std::string::npos, "index 1 leaves the first item");
    check(applied.xml.find("<Item>B</Item>") != std::string::npos, "index 1 edits the second item");

    const char* first =
        R"({"schema":"vise.xml_patch.v1","mod":"cut-a","priority":1,"target":"common:/data/a.xml","ops":[{"op":"remove_node","path":"Paths/Item[text()=gone]"}]})";
    const char* second =
        R"({"schema":"vise.xml_patch.v1","mod":"cut-b","priority":2,"target":"common:/data/a.xml","ops":[{"op":"remove_node","path":"Paths/Item[text()=gone]"}]})";
    vise_vfs::xml_patch::PatchDocument a;
    vise_vfs::xml_patch::PatchDocument b;
    check(parse_doc(first, "1.json", a, error), "parse first remove");
    check(parse_doc(second, "2.json", b, error), "parse second remove");
    std::vector<vise_vfs::xml_patch::PatchDocument> docs{a, b};
    auto removed = vise_vfs::xml_patch::apply_patches("<Paths><Item>gone</Item><Item>stay</Item></Paths>", docs);
    check(removed.ok, "double remove still yields xml");
    check(removed.xml.find("gone") == std::string::npos, "node removed once");
    check(removed.xml.find("stay") != std::string::npos, "sibling remains");
    check(!removed.report.conflicts.empty(), "second remove of the same node conflicts");
}

void test_package_prefixed_patch_sort_and_merge() {
    const char* xml = "<Root><A value=\"10\" /><B>stock</B></Root>";
    const char* pkg_patch = R"({
        "schema":"vise.xml_patch.v1","mod":"pkg_tune","priority":5,
        "target":"common:/data/handling.meta",
        "ops":[
            {"op":"scale_attr","path":"Root/A","attr":"value","factor":2.0},
            {"op":"set_text","path":"Root/B","value":"pkg"}
        ]
    })";
    const char* same_mod_loose = R"({
        "schema":"vise.xml_patch.v1","mod":"pkg_tune","priority":5,
        "target":"common:/data/handling.meta",
        "ops":[]
    })";
    const char* loose_patch = R"({
        "schema":"vise.xml_patch.v1","mod":"loose_tune","priority":6,
        "target":"common:/data/handling.meta",
        "ops":[
            {"op":"set_text","path":"Root/B","value":"loose"}
        ]
    })";
    std::string error;
    vise_vfs::xml_patch::PatchDocument pkg_doc;
    vise_vfs::xml_patch::PatchDocument tie_doc;
    vise_vfs::xml_patch::PatchDocument loose_doc;
    check(parse_doc(pkg_patch, "@pkg/my_pack/patches/tune.vpatch.json", pkg_doc, error),
          "parse @pkg-prefixed patch");
    check(parse_doc(same_mod_loose, "patches/local/tie.vpatch.json", tie_doc, error),
          "parse same-mod tie patch");
    check(parse_doc(loose_patch, "patches/local/tune.vpatch.json", loose_doc, error),
          "parse loose patch");
    std::vector<vise_vfs::xml_patch::PatchDocument> docs{loose_doc, tie_doc, pkg_doc};
    vise_vfs::xml_patch::sort_patches(docs);
    check(docs.size() == 3u && docs[0].source_path == "@pkg/my_pack/patches/tune.vpatch.json" &&
              docs[1].source_path == "patches/local/tie.vpatch.json",
          "@pkg source_path sorts deterministically before loose patches on tie");
    const auto applied = vise_vfs::xml_patch::apply_patches(xml, docs);
    check(applied.ok, "package + loose patch stack ok");
    check(applied.xml.find("value=\"20\"") != std::string::npos, "package scale_attr applied");
    check(applied.xml.find("<B>loose</B>") != std::string::npos, "later loose patch won text overwrite");
    check(applied.report.conflicts.size() == 1u &&
              applied.report.conflicts[0].mod_a == "pkg_tune" &&
              applied.report.conflicts[0].mod_b == "loose_tune",
          "cross-mod text overwrite recorded as conflict");
}

}  // namespace

int main() {
    test_sort_order();
    test_scale_stack_and_exact_names();
    test_clamp_and_entities();
    test_bitsets();
    test_append_remove_upsert();
    test_rejections();
    test_index_and_second_remove_conflict();
    test_package_prefixed_patch_sort_and_merge();
    std::printf("xml_patch_tests: %d passed, %d failed\n", g_passes, g_failures);
    return g_failures == 0 ? 0 : 1;
}
