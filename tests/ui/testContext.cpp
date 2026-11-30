#include "common/frame.h"

namespace
{
using ui::ControlFlag;
using ui::EventType;
using ui::Key;

struct Frame : ui::test::Frame
{
    std::vector<EventType> events;

    ui::Context::Handler record()
    {
        return [this](const ui::Event& event) {
            events.push_back(event.type);
        };
    }
};
}  // namespace

TEST_SUITE_BEGIN("context");

TEST_CASE_FIXTURE(Frame, "cached_label_widths_match_renderer_ink_bounds")
{
    ui::FontId selected = fonts.plain;
    context.fontFor = [&](std::string_view text, bool bold) {
        return bold || text == "font context" ? fonts.kern : selected;
    };
    context.begin(theme, viewport);
    for (auto font : {fonts.plain, fonts.kern, fonts.fallback}) {
        selected = font;
        for (auto text : {"AVAVA", "  AV  ", "", "한글中文", "…"}) {
            for (auto size : {10.0f, 16.0f, 24.0f}) {
                std::unique_ptr<tvg::Text> label(tvg::Text::gen());
                label->font(fonts.manager->textFont(font));
                label->size(size * 72 / 96);
                label->text(text);
                float x = 0, y = 0, width = 0, height = 0;
                label->bounds(&x, &y, &width, &height);
                for (int i = 0; i < 2; ++i)
                    CHECK(context.textWidth(text, size) == doctest::Approx(width));
            }
        }
    }
    selected = fonts.plain;
    CHECK(context.textWidth("AVAVA", 16, true) == context.textWidth("AVAVA", 16, false, "font context"));
    CHECK(context.textWidth("AVAVA", 16) != context.textWidth("AVAVA", 16, true));
    CHECK(context.textWidth("AVAVA") == context.textWidth("AVAVA", theme.fontSize));
    for (size_t i = 0; i < 600; ++i)
        context.textWidth("AVAVA " + std::to_string(i), 16);
    CHECK(context.textWidth("AVAVA", 16, true) == context.textWidth("AVAVA", 16, false, "font context"));
    context.end();
}

TEST_CASE_FIXTURE(Frame, "label_width_cache_does_not_reuse_unloaded_font_faces")
{
    ui::FontId font = fonts.plain;
    context.fontFor = [&](std::string_view, bool) {
        return font;
    };
    context.begin(theme, viewport);
    auto plain = context.textWidth("AVAVA", 16);
    font = fonts.kern;
    auto kern = context.textWidth("AVAVA", 16);
    REQUIRE(kern != plain);
    ui::unloadFonts();
    font = ui::loadFont(ui::test::fontPath("M1Kern.ttf").c_str());
    REQUIRE(font == fonts.plain);
    CHECK(context.textWidth("AVAVA", 16) == kern);
    context.end();
}

TEST_CASE_FIXTURE(Frame, "pointer_capture_and_activation")
{
    context.begin(theme, {0, 0, 200, 100});
    context.control("plain", {0, 0, 50, 50}, record());
    context.control("capture", {100, 0, 50, 50}, record(), true, ControlFlag::Focusable | ControlFlag::Capture);
    context.control("disabled", {0, 50, 50, 50}, record(), false);
    context.end();

    context.pointerDown(110, 10);
    context.pointerMove(190, 90);
    context.pointerUp(190, 90);
    CHECK(events == std::vector<EventType>{EventType::Press, EventType::Drag, EventType::Release});
    CHECK(context.focused() == "capture");

    // A plain control activates only when released inside, and never sees the release itself.
    events.clear();
    context.pointerDown(10, 10);
    context.pointerUp(10, 10);
    CHECK(events == std::vector<EventType>{EventType::Press, EventType::Activate});

    events.clear();
    context.pointerDown(10, 60);
    context.pointerUp(10, 60);
    CHECK(events.empty());
    CHECK(context.focused().empty());
    CHECK(context.controlAt(10, 60));
}

TEST_CASE_FIXTURE(Frame, "keys_follow_focus_and_tab_traversal")
{
    std::vector<Key> keys;
    context.begin(theme, {0, 0, 200, 100});
    context.control("first", {0, 0, 50, 50}, record());
    context.control("inert", {50, 0, 50, 50}, record(), true, ControlFlag::None);
    context.control("editor", {100, 0, 50, 50}, [&](const ui::Event& event) { keys.push_back(event.key); }, true, ControlFlag::Focusable | ControlFlag::TabInput);
    context.end();

    context.key(Key::Tab);
    CHECK(context.focused() == "first");
    context.key(Key::Tab);
    CHECK(context.focused() == "editor");
    context.key(Key::Tab);
    context.key(Key::Enter, {.shift = true});
    CHECK(context.focused() == "editor");
    CHECK(keys == std::vector<Key>{Key::Tab, Key::Enter});

    context.focus("first");
    context.key(Key::Tab, {.shift = true});
    CHECK(context.focused() == "editor");
}

TEST_CASE_FIXTURE(Frame, "wheel_reaches_the_topmost_scrollable_control")
{
    float scrolled = 0;
    context.begin(theme, {0, 0, 100, 100});
    context.control("list", {0, 0, 100, 100}, [&](const ui::Event& event) { scrolled += event.y; }, true, ControlFlag::Scrollable);
    context.control("row", {0, 0, 100, 20}, record());
    context.end();

    context.pointerPosition(10, 10);
    CHECK(context.wheel(-2));
    CHECK(scrolled == -2);
    CHECK(events.empty());
    context.pointerPosition(150, 10);
    CHECK(!context.wheel(-2));
}

TEST_CASE_FIXTURE(Frame, "modal_blocks_earlier_controls_and_restores_focus")
{
    bool dismissed = false;
    auto frame = [&](bool modal) {
        context.begin(theme, {0, 0, 100, 100});
        context.control("under", {0, 0, 100, 100}, record());
        if (modal) {
            context.modal("dialog", [&] { dismissed = true; });
            context.control("dialog", {40, 40, 20, 20}, record());
        }
        context.end();
    };
    frame(false);
    context.focus("under");
    frame(true);
    CHECK(context.focused() == "dialog");
    context.pointerDown(5, 5);
    CHECK(events.empty());
    context.key(Key::Escape);
    CHECK(dismissed);
    frame(false);
    CHECK(context.focused() == "under");
}

TEST_CASE_FIXTURE(Frame, "paints_are_reused_until_their_inputs_change")
{
    auto draw = [&](float width) {
        context.begin(theme, {0, 0, 100, 100});
        context.rect({0, 0, width, 10}, theme.accent);
        context.clip({0, 20, 50, 50}, [&] { context.line(0, 20, 50, 20, theme.border); });
        context.end();
        return context.scene()->paints().front();
    };
    auto first = draw(10);
    CHECK(context.scene()->paints().size() == 2);
    CHECK(draw(10) == first);
    CHECK(draw(20) != first);

    context.begin(theme, {0, 0, 100, 100});
    context.end();
    CHECK(context.scene()->paints().empty());
}

TEST_CASE_FIXTURE(Frame, "layers_shift_and_fade_retained_paints")
{
    auto draw = [&](float y, float opacity) {
        context.begin(theme, {0, 0, 100, 100});
        context.layer({.y = y, .opacity = opacity}, [&] { context.rect({0, 0, 10, 10}, theme.accent); });
        context.end();
        REQUIRE(context.scene()->paints().size() == 1);
        return context.scene()->paints().front();
    };
    auto paint = draw(8, 0.5f);
    REQUIRE(paint->type() == tvg::Type::Scene);
    auto layer = static_cast<tvg::Scene*>(paint);
    REQUIRE(layer->paints().size() == 1);
    auto rect = layer->paints().front();
    CHECK(layer->transform().e23 == 8);
    CHECK(layer->opacity() == 128);

    CHECK(draw(4, 0.25f) == layer);
    CHECK(layer->paints().front() == rect);
    CHECK(layer->transform().e23 == 4);
    CHECK(layer->opacity() == 64);

    CHECK(draw(0, 1)->type() == tvg::Type::Shape);
}

TEST_CASE_FIXTURE(Frame, "layer_groups_ease_in_when_they_appear")
{
    auto draw = [&](double seconds, std::string_view group) {
        context.begin(theme, {0, 0, 100, 100}, seconds);
        if (!group.empty()) {
            for (float y : {0.0f, 20.0f})
                context.layer({.enter = {.group = group}}, [&] { context.rect({0, y, 10, 10}, theme.accent); });
        }
        context.end();
        return std::vector<tvg::Paint*>(context.scene()->paints().begin(), context.scene()->paints().end());
    };
    auto rows = draw(1, "list");
    REQUIRE(rows.size() == 2);
    CHECK(rows[0]->opacity() == 0);
    CHECK(rows[0]->transform().e23 == 8);
    CHECK(context.nextFrame().has_value());

    rows = draw(1.1, "list");
    REQUIRE(rows.size() == 2);
    CHECK(rows[0]->opacity() > rows[1]->opacity());
    CHECK(rows[1]->opacity() > 0);
    CHECK(rows[0]->transform().e23 < rows[1]->transform().e23);

    rows = draw(1.26, "list");
    REQUIRE(rows.size() == 2);
    CHECK(rows[0]->opacity() == 255);
    CHECK(rows[0]->transform().e23 == 0);
    CHECK(rows[1]->transform().e23 > 0);

    rows = draw(1.28, "list");
    REQUIRE(rows.size() == 2);
    CHECK(rows[0]->type() == tvg::Type::Shape);
    CHECK(!context.nextFrame());
    CHECK(draw(2, "list")[0]->type() == tvg::Type::Shape);

    draw(3, {});
    CHECK(draw(3.1, "list")[0]->opacity() == 0);
    CHECK(draw(4, "list")[0]->type() == tvg::Type::Shape);
    CHECK(draw(4.1, "other")[0]->opacity() == 0);
}

TEST_CASE_FIXTURE(Frame, "layer_entrances_follow_their_settings")
{
    auto draw = [&](double seconds) {
        context.begin(theme, {0, 0, 100, 100}, seconds);
        for (float y : {0.0f, 20.0f})
            context.layer({.opacity = 0.5f, .enter = {.group = "panel", .x = -24, .y = 0, .opacity = 1, .duration = 1, .stagger = 0}}, [&] { context.rect({0, y, 10, 10}, theme.accent); });
        context.end();
        return std::vector<tvg::Paint*>(context.scene()->paints().begin(), context.scene()->paints().end());
    };
    auto rows = draw(1);
    REQUIRE(rows.size() == 2);
    CHECK(rows[0]->transform().e13 == -24);
    CHECK(rows[0]->transform().e23 == 0);
    CHECK(rows[0]->opacity() == 128);

    rows = draw(1.5);
    REQUIRE(rows.size() == 2);
    CHECK(rows[0]->transform().e13 == -3);
    CHECK(rows[1]->transform().e13 == -3);

    rows = draw(2);
    REQUIRE(rows.size() == 2);
    CHECK(rows[0]->transform().e13 == 0);
    CHECK(rows[0]->opacity() == 128);
    CHECK(!context.nextFrame());
}

TEST_CASE_FIXTURE(Frame, "frame_requests_keep_the_earliest_time")
{
    context.begin(theme, {0, 0, 10, 10}, 2.0);
    CHECK(!context.nextFrame());
    context.requestFrameAt(5.0);
    context.requestAnimationFrame();
    context.requestFrameAt(-1.0);
    context.end();
    CHECK(context.nextFrame() == doctest::Approx(2.0 + 1.0 / 60));
}

TEST_CASE_FIXTURE(Frame, "scroll_regions_clamp_and_release_exhausted_directions")
{
    float outer = 0, inner = 0;
    context.begin(theme, {0, 0, 200, 100});
    context.scroll("outer", {0, 0, 200, 100}, outer, 200.0f);
    context.scroll("inner", {0, 0, 100, 100}, inner, 36.0f);
    context.end();
    context.pointerPosition(10, 10);
    CHECK(!context.wheel(1));
    CHECK(context.wheel(-1));
    CHECK(inner == 36);
    CHECK(outer == 0);
    CHECK(context.wheel(-1));
    CHECK(outer == 36);
    CHECK(context.wheel(1));
    CHECK(inner == 0);

    context.begin(theme, {0, 0, 200, 100});
    context.scroll("outer", {0, 0, 200, 100}, outer, 0.0f);
    context.end();
    CHECK(outer == 0);
    CHECK(!context.wheel(-1));
}

TEST_CASE_FIXTURE(Frame, "scroll_regions_support_rows_and_horizontal_strips")
{
    size_t row = 0;
    float x = 0;
    context.begin(theme, {0, 0, 200, 100});
    context.scroll("rows", {0, 0, 100, 100}, row, size_t(5), {.step = 3});
    context.scroll("tabs", {100, 0, 100, 100}, x, 100.0f, {.step = 48, .horizontal = true});
    context.end();
    context.pointerPosition(10, 10);
    CHECK(context.wheel(-0.1f));
    CHECK(row == 0);
    CHECK(context.wheel(-0.25f));
    CHECK(row == 1);
    CHECK(context.wheel(-2));
    CHECK(row == 5);
    CHECK(!context.wheel(-1));
    CHECK(context.wheel(0.1f));
    CHECK(row == 5);
    CHECK(context.wheel(0.25f));
    CHECK(row == 4);
    context.pointerPosition(110, 10);
    CHECK(context.wheel(-1));
    CHECK(x == 48);
    CHECK(context.wheel(0, 1));
    CHECK(x == 96);
}

TEST_CASE_FIXTURE(Frame, "pixel_wheel_moves_pixel_offsets_exactly_and_rows_by_steps")
{
    size_t row = 0;
    float list = 0, x = 0, y = 0;
    context.begin(theme, {0, 0, 300, 100});
    context.scroll("rows", {0, 0, 100, 100}, row, size_t(5), {.step = 3});
    context.scroll("list", {100, 0, 100, 100}, list, 500.0f, {.step = 60});
    context.scroll("page", {200, 0, 100, 100}, x, y, 100.0f, 300.0f);
    context.end();
    context.pointerPosition(10, 10);
    CHECK(context.wheel(-ui::wheelStepPixels, 0, true));
    CHECK(row == 3);
    context.pointerPosition(110, 10);
    CHECK(context.wheel(-7.5f, 0, true));
    CHECK(list == 7.5f);
    context.pointerPosition(210, 10);
    CHECK(context.wheel(-4, 6, true));
    CHECK(x == 6);
    CHECK(y == 4);
}

TEST_CASE_FIXTURE(Frame, "two_axis_scroll_regions_handle_wheel_and_keyboard")
{
    float x = 0, y = 0;
    context.begin(theme, {0, 0, 200, 100});
    context.scroll("page", {0, 0, 200, 100}, x, y, 100.0f, 300.0f);
    context.end();
    context.pointerPosition(10, 10);
    CHECK(context.wheel(-1, 1));
    CHECK(x == 36);
    CHECK(y == 36);
    CHECK(context.scrollKey("page", Key::PageDown));
    CHECK(y == 126);
    CHECK(context.scrollKey("page", Key::Home));
    CHECK(x == 0);
    CHECK(y == 0);
    CHECK(context.scrollKey("page", Key::End));
    CHECK(y == 300);
    CHECK(!context.wheel(-1));
    CHECK(!context.scrollKey("page", Key::Enter));
}

TEST_SUITE_END();
