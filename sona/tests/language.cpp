#include "sona/language.hpp"
#include <gtest/gtest.h>
#include <unistd.h>
#include <fstream>

namespace
{
using namespace sona;
using namespace sona::lang;
Evaluation
compile (std::string text, std::filesystem::path path = "test.sona") {
    auto p = parse ({ path, std::move (text) });
    if (!p.errors.empty())
        return { {}, p.errors };
    return evaluate (p.statements);
}
std::shared_ptr<const Composition>
song (std::string text) {
    auto e = compile (text);
    for (auto& d : e.errors)
        ADD_FAILURE() << d.format();
    return e.composition;
}
std::vector<Tick>
starts (const Composition& c, Window w) {
    auto              events = c.events (w).value();
    std::vector<Tick> result;
    for (auto& e : events)
        result.push_back (e.tick);
    return result;
}
TEST (Parser, SpansPrecedenceCommentsAndMultiline) {
    auto p =
        parse ({ "score.sona", "/* x */\nx = -(1 +\n 2) * 3 - 4/2\ny = \"рэп\\n\\\"\" // text\n" });
    ASSERT_TRUE (p.errors.empty());
    ASSERT_EQ (p.statements.size(), 2U);
    auto& x = p.statements[0].children[0];
    EXPECT_EQ (x.text, "-");
    EXPECT_EQ (x.children[0].text, "*");
    EXPECT_EQ (x.children[1].text, "/");
    EXPECT_EQ (p.statements[1].children[0].text, "рэп\n\"");
    EXPECT_TRUE (parse ({ "<repl>", "fn a(x) {\n ret x\n" }).incomplete);
    EXPECT_TRUE (parse ({ "<repl>", "x = [tone,\n" }).incomplete);
    EXPECT_FALSE (parse ({ "bad.sona", "x = [tone tone]\n" }).errors.empty());
}
TEST (Language, IndependentDiagnosticsSuppressDependentNames) {
    auto e = compile ("a = []\nb = [a]\nc = tone { length = 80_Hz }\nplay b\n");
    ASSERT_EQ (e.errors.size(), 2U);
    EXPECT_NE (e.errors[0].format().find ("use [-]"), std::string::npos);
    EXPECT_NE (e.errors[1].format().find ("test.sona:3:21"), std::string::npos);
    EXPECT_NE (e.errors[1].format().find ("^^^^^"), std::string::npos);
}
TEST (Language, HalfOpenCellsPointsAndSubdivisions) {
    auto c = song ("tempo = 1_cps\nroll = sub { tone, tone }\np = [tone, -, tone, roll]\nplay p");
    ASSERT_TRUE (c);
    EXPECT_EQ (
        starts (*c, { 0, 1000000000 }),
        (std::vector<Tick>{ 0, 500000000, 750000000, 875000000 })
    );
    auto left = starts (*c, { 0, 750000000 }), right = starts (*c, { 750000000, 1000000000 });
    left.insert (left.end(), right.begin(), right.end());
    EXPECT_EQ (left, starts (*c, { 0, 1000000000 }));
    c = song ("tempo = 1_cps\ngrid = points\nplay clip { par = [[tone,tone,tone]] }");
    ASSERT_TRUE (c);
    EXPECT_EQ (
        starts (*c, { 0, 2000000000 }),
        (std::vector<Tick>{ 0, 500000000, 1000000000, 1500000000 })
    );
    c = song ("tempo = 1_cps\nroll = sub { tone,tone }\np = [roll,roll]\nplay p");
    ASSERT_TRUE (c);
    EXPECT_EQ (
        starts (*c, { 0, 1000000000 }),
        (std::vector<Tick>{ 0, 250000000, 500000000, 750000000 })
    );
    c = song ("tempo = 1_cps\np = [tone,tone,tone]\nplay p");
    ASSERT_TRUE (c);
    EXPECT_EQ (
        starts (*c, { 0, 1000000001 }),
        (std::vector<Tick>{ 0, 333333334, 666666667, 1000000000 })
    );
}
TEST (Language, FunctionsTypesMetersAndRecursion) {
    std::string f = "fn shorten(sound: Sound, limit = 80_ms) { ret sound { length = limit } }\n";
    EXPECT_TRUE (compile (f + "x = shorten(tone { A2 })").errors.empty());
    EXPECT_FALSE (compile (f + "x = shorten(echo {})").errors.empty());
    EXPECT_FALSE (compile (f + "x = shorten(tone {}, 80_Hz)").errors.empty());
    for (auto text : { "tempo = 0_cps",
                       "meter = 3/3",
                       "x = tone { 45 }",
                       "x = sub { echo {} }",
                       "a = b\nb = a",
                       "x = [tone,[tone]]",
                       "x = midi(128)",
                       "x = tone { A2, freq = A2 }",
                       "x = array [tone]\ny = x[1]",
                       "fn f(x) { ret f(x) }\ny = f(1)" })
        EXPECT_FALSE (compile (text).errors.empty()) << text;
    for (auto meter : { "3/4", "4/4" }) {
        auto s = song ("tempo = 0.5_cps\nmeter = " + std::string (meter) + "\np = [tone]\nplay p");
        ASSERT_TRUE (s);
        EXPECT_EQ (s->next_bar (1), 2000000000);
    }
    auto s = song ("tempo = 120_bpm\nmeter = 6/8\np = [tone]\nplay p");
    ASSERT_TRUE (s);
    EXPECT_EQ (s->next_bar (1), 1500000000);
}
TEST (Language, ScopedKitsImportsAndExplicitArrays) {
    auto s = song (
        "import drums::studio as kit_a\nwith kit_a as verse {\n groove = [bd, -, "
        "dry_kick]\n}\nintro = with kit_a { ret [kicks[0], tick] }\nplay seq(intro, verse::groove)"
    );
    ASSERT_TRUE (s);
    EXPECT_EQ (starts (*s, { 0, 2000000001 }), (std::vector<Tick>{ 0, 1000000000, 2000000000 }));
}
TEST (Language, ClipFieldsComposeAlongsideTheSequenceFunction) {
    auto c = song (R"(tempo = 1_cps
a = [tone, -]
b = [-, tone]
layer = clip { par = [seq(a, b), b], dur = 2_bars }
parts = clip { seq = [layer, layer] }
fn as_clip(x: Clip) { ret x }
fn repeat_parts() { ret as_clip(parts { seq = [layer, layer] }) }
play repeat_parts())");
    ASSERT_TRUE (c);
    EXPECT_EQ (c->musical_end, 4000000000);
    EXPECT_EQ (
        starts (*c, { 0, 4000000000 }),
        (std::vector<Tick>{ 0,
                            500000000,
                            1500000000,
                            1500000000,
                            2000000000,
                            2500000000,
                            3500000000,
                            3500000000 })
    );
    for (auto fields : { "par=[tone], seq=[tone]",
                         "parallel=[tone]",
                         "sequential=[tone]",
                         "par=[tone], duration=1_bar" })
        EXPECT_FALSE (compile (std::string ("play clip {") + fields + "}").errors.empty())
            << fields;
}
TEST (Language, ClipBoundariesAndExternalTails) {
    const std::string setup =
        "tempo = 1_cps\np = [tone {length = 100_ms}]\nroom = echo {delay=250_ms}\n";
    auto a = song (
        setup + "wet = p { effects = [room] }\nplay clip { par = [wet], dur=50_ms }"
    );
    auto b = song (
        setup +
        "dry = clip { par = [p], dur=50_ms }\nwet = dry { effects = [room] }\nplay clip "
        "{ seq = [wet, dry] }"
    );
    ASSERT_TRUE (a);
    ASSERT_TRUE (b);
    EXPECT_EQ (a->audible_end, 50000000);
    EXPECT_EQ (b->musical_end, 100000000);
    EXPECT_EQ (b->audible_end, 300000000);
    EXPECT_EQ (starts (*b, { 50000000, 50000001 }), (std::vector<Tick>{ 50000000 }));
    auto conflict = compile (setup + "a = clip { par=[p], tempo=2_cps }\nplay [p,a]");
    EXPECT_FALSE (conflict.errors.empty());
    auto unreachable = compile (setup + "play clip { seq=[p,p] }");
    EXPECT_FALSE (unreachable.errors.empty());
}
TEST (Language, CurvesValidateCoordinatesHandlesAndDimensions) {
    auto base = "p = [tone]\nx = clip { par = [p], dur = 2_bars }\n";
    auto s    = song (
        base +
        std::string (
            "play x { effects = [echo {delay = keypoints [(0_s,250_ms),(2_s,125_ms,step)], wet = "
            "keypoints [(0,0),(0.3,0.6,fadein),(1,0,bezier {out=(0.2,0),in=(0.8,1)})]}] }"
        )
    );
    ASSERT_TRUE (s);
    EXPECT_GT (s->scene.definitions.size(), 1U);
    for (auto curve : { "[(0.1,0)]",
                        "[(0,0),(1_s,1)]",
                        "[(0,0),(0,1)]",
                        "[(0,1_s)]",
                        "[(0,0),(1,1,bezier {out=(0.9,0),in=(0.8,1)})]" })
        EXPECT_FALSE (
            compile (std::string ("x=echo {wet=keypoints ") + curve + "}").errors.empty()
        );
}
TEST (Language, FirstCompositionHasExactBarAndLayerOrder) {
    auto          path = std::filesystem::path (std::getenv ("SONA_FIRST_EXAMPLE"));
    std::ifstream in (path);
    auto          e = compile ({ std::istreambuf_iterator<char> (in), {} }, path);
    for (auto& d : e.errors)
        ADD_FAILURE() << d.format();
    ASSERT_TRUE (e.composition);
    auto& c = *e.composition;
    EXPECT_EQ (c.musical_end, 4000000000);
    EXPECT_TRUE (c.audible_end);
    EXPECT_EQ (
        starts (c, { 0, 4000000001 }),
        (std::vector<Tick>{ 0,
                            0,
                            0,
                            500000000,
                            1000000000,
                            1000000000,
                            1500000000,
                            2000000000,
                            2000000000,
                            2500000000,
                            3000000000,
                            3000000000,
                            3500000000 })
    );
    auto both = c.events ({ 0, 1 }).value();
    EXPECT_NE (
        std::get<Trigger> (both[0].event).definition,
        std::get<Trigger> (both[1].event).definition
    );
}
TEST (Language, CheckUnusedFunctionsAndReportBothConstraints) {
    for (auto src : { "fn bad(x) { ret missing(x) }",
                      "fn bad(x) { a=x }",
                      "fn bad(x: Mistyped) { ret x }",
                      "fn bad(x) { ret bad(x) }" })
        EXPECT_FALSE (compile (src).errors.empty()) << src;
    auto e = compile ("fn incompatible(x) {\n a=sine(x)\n ret perc(x,1_s)*a\n}");
    ASSERT_FALSE (e.errors.empty());
    EXPECT_NE (e.errors.front().format().find ("test.sona:2:"), std::string::npos);
}
TEST (Language, EditsKeepOriginalSoundAndEffectAndAcceptScopedTempo) {
    auto s = song (
        "tempo=1_cps\na=tone {A2}\nb=a {freq=220_Hz}\nroom=echo {}\nquick=room "
        "{delay=50_ms}\np=[a,b]\npart=clip {par=[p],dur=1_bar}\nfast=part "
        "{tempo=2_cps,effects=[quick]}\nplay clip {seq=[fast,part]}"
    );
    ASSERT_TRUE (s);
    EXPECT_EQ (s->musical_end, 1500000000);
    EXPECT_EQ (
        starts (*s, { 1, 1500000000 }),
        (std::vector<Tick>{ 250000000, 500000000, 1000000000 })
    );
    EXPECT_EQ (s->next_bar (250000000), 500000000);
    EXPECT_EQ (s->next_bar (500000001), 1500000000);
    EXPECT_TRUE (compile ("p=tone {C-1}\nq=tone {C#-1}\nf=(1\n + 2)").errors.empty());
}
TEST (Language, LocalModuleRelativeSampleAndCyclicImports) {
    char dir[] = "/tmp/sona-modules-XXXXXX";
    ASSERT_TRUE (mkdtemp (dir));
    struct Cleanup {
        std::filesystem::path p;
        ~Cleanup () {
            std::filesystem::remove_all (p);
        }
    } cleanup{ dir };
    auto base = std::filesystem::path (dir);
    std::ofstream (base / "a.sona") << "import b\n";
    std::ofstream (base / "b.sona") << "import a\n";
    auto bad = compile ("import a", base / "set.sona");
    ASSERT_FALSE (bad.errors.empty());
    EXPECT_NE (bad.errors.front().format().find ("cyclic import:"), std::string::npos);
    if (auto wav = getenv ("SONA_TEST_SAMPLE"); wav && *wav) {
        std::filesystem::copy_file (wav, base / "sound.wav");
        std::ofstream (base / "a.sona")
            << "kit_a = kit { note=sample {\"sound.wav\"} }\nplay missing\n";
        auto ok = compile ("import a::kit_a as drums\nplay drums::note", base / "set.sona");
        for (auto& d : ok.errors)
            ADD_FAILURE() << d.format();
        ASSERT_TRUE (ok.composition);
        EXPECT_EQ (
            std::get<proto::BufLoad> (ok.composition->scene.buffers[0]).path,
            std::filesystem::canonical (base / "sound.wav").string()
        );
    }
}

}  // namespace
