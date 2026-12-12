#include <stdlib.h>

#include "fakes.h"
#include "hud.h"
#include "route_fixture.h"
#include "test.h"

static void draw(double lat, double lon, int zoom, hud_state_t state, int width, int height) {
    map_view_t view;
    map_view__set(&view, lat, lon, zoom);
    hud__draw(&view, &state, width, height);
}

static void shows_centre_coordinates(void) {
    draw(50.0614, 19.9372, 18, (hud_state_t){0}, 240, 135);
    CHECK(fakes__find_prefix("50.0614") != NULL);
    CHECK(fakes__find_prefix("50.0614")->x > 0);
}

static void negative_coordinates_keep_sign(void) {
    draw(-33.8688, -70.6693, 18, (hud_state_t){0}, 240, 135);
    const fake_draw_t *text = fakes__find_prefix("-33.868");
    CHECK(text != NULL);
    if (text != NULL) CHECK(strstr(text->text, ", -70.669") != NULL);
}

static void shows_zoom_and_nav_mode_icon(void) {
    draw(0, 0, 7, (hud_state_t){0}, 240, 135);
    CHECK(fakes__find_string("z7") != NULL);
    CHECK_EQ(fakes__count(FAKE_ICON), 1u); /* The search box's magnify. */

    fakes__reset();
    draw(0, 0, 7, (hud_state_t){.nav_mode = HUD_NAV_UP_DOWN}, 240, 135);
    const fake_draw_t *icon = fakes__find_icon("arrow-up-down");
    const fake_draw_t *text = fakes__find_string("z7");
    CHECK(icon != NULL && text != NULL);
    if (icon != NULL && text != NULL) CHECK(icon->x < text->x);

    fakes__reset();
    draw(0, 0, 7, (hud_state_t){.nav_mode = HUD_NAV_LEFT_RIGHT}, 240, 135);
    CHECK(fakes__find_icon("arrow-left-right") != NULL);
}

static void zoom_buttons_only_when_enabled(void) {
    draw(0, 0, 7, (hud_state_t){0}, 240, 135);
    CHECK(fakes__find_icon("plus") == NULL);
    fakes__reset();
    draw(0, 0, 7, (hud_state_t){.zoom_buttons = true}, 240, 135);
    const fake_draw_t *plus = fakes__find_icon("plus");
    const fake_draw_t *minus = fakes__find_icon("minus");
    CHECK(plus != NULL && minus != NULL);
    if (plus != NULL && minus != NULL) {
        hud_rect_t in = hud__button_rect(HUD_BUTTON_ZOOM_IN, 240, 135);
        hud_rect_t out = hud__button_rect(HUD_BUTTON_ZOOM_OUT, 240, 135);
        CHECK(plus->x > in.x && plus->x + plus->w < in.x + in.w);
        CHECK(minus->y > plus->y);
        CHECK(in.x + in.w <= 240 && out.y + out.h <= 135);
        CHECK(in.y + in.h <= out.y);
    }
}

static void status_and_hint_show_icons(void) {
    hud_state_t state = {.status = "No Wi-Fi", .status_icon = "wifi-cancel", .nav_mode = HUD_NAV_UP_DOWN};
    state.hint[0] = "Move up/down";
    state.hint_icon = "arrow-up-down";
    draw(0, 0, 7, state, 240, 135);
    CHECK(fakes__find_icon("wifi-cancel") != NULL);
    const fake_draw_t *hint = fakes__find_string("Move up/down");
    bool hint_icon = false;
    for (size_t i = 0; hint != NULL && i < fakes.draw_count; ++i) {
        const fake_draw_t *d = &fakes.draws[i];
        hint_icon |= d->kind == FAKE_ICON && strcmp(d->text, "arrow-up-down") == 0 && d->y > 135 / 2;
    }
    CHECK(hint_icon);
    if (hint != NULL) CHECK_EQ(hint->y + 8 + 4, 135 - 4);
}

static void search_box_fills_top_row_before_zoom(void) {
    map_view_t view;
    map_view__set(&view, 0, 0, 15);
    hud_state_t state = {0};
    hud__draw(&view, &state, 135, 240);
    const fake_draw_t *placeholder = fakes__find_string("Search");
    const fake_draw_t *zoom = fakes__find_string("z15");
    const fake_draw_t *coordinates = fakes__find_prefix("0.00000");
    CHECK(placeholder != NULL && zoom != NULL && coordinates != NULL);
    if (placeholder == NULL || zoom == NULL || coordinates == NULL) return;
    CHECK_EQ(placeholder->y, zoom->y);
    CHECK(coordinates->y > zoom->y);
    hud_rect_t box = hud__search_rect(&view, &state, 135);
    CHECK_EQ(box.x, 4);
    CHECK(box.x + box.w < zoom->x);
    CHECK(fakes__find_icon("magnify") != NULL);
}

static void search_box_shows_place_name_cut_to_fit(void) {
    draw(0, 0, 15, (hud_state_t){.pin = true, .place = "Wawel, Kraków, Poland"}, 240, 135);
    CHECK(fakes__find_string("Wawel") != NULL);
    CHECK(fakes__find_string("Search") == NULL);
    fakes__reset();
    draw(0, 0, 15, (hud_state_t){.place = "Muzeum Narodowe w Krakowie Gmach Główny Kraków"}, 135, 240);
    const fake_draw_t *name = fakes__find_prefix("Muzeum");
    CHECK(name != NULL);
    if (name == NULL) return;
    size_t len = strlen(name->text);
    CHECK(len > 3 && strcmp(name->text + len - 3, "...") == 0);
    hud_rect_t box = hud__search_rect(&(map_view_t){.zoom = 15}, &(hud_state_t){0}, 135);
    CHECK(name->x + (int)(len * 6) <= box.x + box.w);
    fakes__reset();
    draw(0, 0, 15, (hud_state_t){.place = "Zażółć gęślą jaźń łódź"}, 135, 240);
    name = fakes__find_prefix("Zażółć");
    CHECK(name != NULL);
    if (name != NULL) CHECK_STR(name->text, "Zażółć gę...");
}

static void scale_bar_picks_round_distance(void) {
    draw(50.06, 19.94, 15, (hud_state_t){0}, 240, 135);
    CHECK(fakes__find_string("200 m") != NULL);
    fakes__reset();
    draw(50.06, 19.94, 5, (hud_state_t){0}, 240, 135);
    CHECK(fakes__find_string("200 km") != NULL);
}

static void shows_attribution_and_status(void) {
    draw(0, 0, 3, (hud_state_t){.status = "Loading"}, 240, 135);
    CHECK(fakes__find_string("(c) OpenStreetMap") != NULL);
    CHECK(fakes__find_string("Loading") != NULL);
    fakes__reset();
    draw(0, 0, 3, (hud_state_t){0}, 240, 135);
    CHECK(fakes__find_string("Loading") == NULL);
}

static void hint_is_centred_on_bottom_edge(void) {
    draw(0, 0, 3, (hud_state_t){.hint = {"Zoom in/out", "Tip: hold Select"}, .hint_icon = "plus"}, 240, 135);
    const fake_draw_t *first = fakes__find_string("Zoom in/out");
    const fake_draw_t *second = fakes__find_string("Tip: hold Select");
    CHECK(first != NULL && second != NULL);
    if (first != NULL && second != NULL) {
        CHECK(second->y > first->y);
        CHECK_EQ(second->y + 8 + 4, 135 - 4);
        int pill = (int)strlen("Zoom in/out") * 6 + 8 + 12 + 3;
        int left = first->x - 4 - 12 - 3;
        CHECK(abs(left + pill / 2 - 120) <= 1);
    }
}

static void pin_tip_marks_the_place(void) {
    map_view_t view;
    map_view__set(&view, 50.0, 20.0, 12);
    hud_state_t state = {.pin = true, .pin_lat = 50.0, .pin_lon = 20.0};
    fakes.draw_count = 0;
    hud__draw(&view, &state, 240, 135);
    const fake_draw_t *pin = NULL;
    for (size_t i = 0; i < fakes.draw_count; ++i) {
        const fake_draw_t *d = &fakes.draws[i];
        if (d->kind == FAKE_ICON && strcmp(d->text, "map-marker") == 0) pin = d;
    }
    CHECK(pin != NULL);
    if (pin != NULL) {
        CHECK_EQ(pin->x + pin->w / 2, 120);
        CHECK_EQ(pin->y + pin->h - 2, 135 / 2);
    }
    state.pin_lat = -10.0;
    fakes.draw_count = 0;
    hud__draw(&view, &state, 240, 135);
    CHECK(fakes__find_icon("map-marker") == NULL);
}

static void me_dot_marks_gps_position(void) {
    map_view_t view;
    map_view__set(&view, 50.0, 20.0, 12);
    hud_state_t state = {.me = true, .me_lat = 50.0, .me_lon = 20.0};
    hud__draw(&view, &state, 240, 135);
    const fake_draw_t *dot = NULL;
    for (size_t i = 0; i < fakes.draw_count; ++i) {
        if (fakes.draws[i].kind == FAKE_CIRCLE && fakes.draws[i].color == 0x1C9F) dot = &fakes.draws[i];
    }
    CHECK(dot != NULL);
    if (dot != NULL) CHECK(dot->x == 120 && dot->y == 135 / 2);
    state.me_lat = -10.0;
    fakes.draw_count = 0;
    hud__draw(&view, &state, 240, 135);
    CHECK_EQ(fakes__count(FAKE_CIRCLE), 1u); /* Only the crosshair's centre. */
}

static void locate_button_bottom_right_shows_fix(void) {
    draw(0, 0, 7, (hud_state_t){0}, 240, 135);
    CHECK(fakes__find_icon("crosshairs") == NULL);
    fakes__reset();
    draw(0, 0, 7, (hud_state_t){.locate_button = true}, 240, 135);
    const fake_draw_t *icon = fakes__find_icon("crosshairs");
    CHECK(icon != NULL);
    hud_rect_t rect = hud__button_rect(HUD_BUTTON_LOCATE, 240, 135);
    hud_rect_t out = hud__button_rect(HUD_BUTTON_ZOOM_OUT, 240, 135);
    CHECK(rect.x + rect.w == 240 - 4 && rect.y + rect.h < 135 - 8 && rect.y >= out.y + out.h);
    if (icon != NULL) CHECK(icon->x > rect.x && icon->y > rect.y);
    fakes__reset();
    draw(0, 0, 7, (hud_state_t){.locate_button = true, .me = true, .following = true}, 240, 135);
    icon = fakes__find_icon("crosshairs-gps");
    CHECK(icon != NULL);
    if (icon != NULL) CHECK_EQ(icon->color, 0xFB20);
}

static bool overlaps(int ax, int ay, int aw, int ah, hud_rect_t b) {
    return ax < b.x + b.w && b.x < ax + aw && ay < b.y + b.h && b.y < ay + ah;
}

/* Under the status pill on the left, clear of the right-hand buttons. */
static void gps_status_clear_of_buttons(void) {
    const char *text = "GPS 3/3: 4/4 locked, 99 seen";
    hud_state_t state = {.gps_status = text, .zoom_buttons = true, .locate_button = true};
    for (int height = 135; height <= 320; height += 185) {
        fakes__reset();
        draw(0, 0, 7, state, 240, height);
        const fake_draw_t *pill = NULL;
        for (size_t i = 0; i < fakes.draw_count; ++i) {
            if (fakes.draws[i].kind == FAKE_ROUND_RECT && fakes.draws[i].y == 4 + 2 * 18) pill = &fakes.draws[i];
        }
        CHECK(pill != NULL && fakes__find_string(text) != NULL);
        if (pill == NULL) continue;
        for (int button = HUD_BUTTON_ZOOM_IN; button <= HUD_BUTTON_LOCATE; ++button) {
            CHECK(!overlaps(pill->x, pill->y, pill->w, pill->h, hud__button_rect(button, 240, height)));
        }
    }
    fakes__reset();
    state.status = "Loading";
    draw(0, 0, 7, state, 240, 135);
    const fake_draw_t *gps = fakes__find_string(text);
    const fake_draw_t *loading = fakes__find_string("Loading");
    CHECK(gps != NULL && loading != NULL);
    if (gps != NULL && loading != NULL) CHECK(gps->y > loading->y + 8);
}

static void speed_box_bottom_left_above_scale(void) {
    draw(0, 0, 7, (hud_state_t){0}, 240, 320);
    CHECK(fakes__find_string("km/h") == NULL);
    fakes__reset();
    draw(0, 0, 7, (hud_state_t){.speed = true, .speed_kmh = 42}, 240, 320);
    const fake_draw_t *number = fakes__find_string("42");
    const fake_draw_t *unit = fakes__find_string("km/h");
    CHECK(number != NULL && unit != NULL);
    if (number != NULL && unit != NULL) {
        CHECK(number->x < 60 && unit->y > number->y);
        CHECK(unit->y + 8 < 320 - 4 - 8 - 6);
    }
}

static void banner_replaces_search_and_route_is_drawn(void) {
    route_t route;
    CHECK_EQ(route__parse(s_route_json, strlen(s_route_json), &route), BRUCE_OK);
    hud_state_t state = {
        .route = &route,
        .banner_step = &route.steps[1],
        .banner_distance = "350 m",
        .banner_text = "Turn left onto a street whose name is far too long for one line",
        .banner_then = "Arrive at the destination",
        .summary = "690 m, 2 min",
    };
    draw(50.06, 19.93, 16, state, 240, 320);
    CHECK(fakes__find_string("Search") == NULL);
    CHECK(fakes__find_string("z16") == NULL);
    CHECK(fakes__find_string("350 m") != NULL);
    CHECK(fakes__find_prefix("Turn left onto a street") != NULL);
    CHECK(fakes__find_string("Then arrive at the destination") != NULL);
    CHECK(fakes__find_string("690 m, 2 min") != NULL);
    const fake_draw_t *first = fakes__find_prefix("Turn left onto");
    CHECK(first != NULL && first->x + 6 * (int)strlen(first->text) <= 240);
    CHECK_STR(first->text, "Turn left onto a street whose");
    CHECK(fakes__find_string("name is far too long for on...") != NULL);
    CHECK(fakes__count(FAKE_LINE) > 25);     /* Route line and arrow. */
    CHECK(fakes__count(FAKE_TRIANGLE) == 1); /* The arrowhead. */
    route__free(&route);
}

/* Grey would dither into dots. */
static void epaper_panels_are_black(void) {
    fakes.epaper = true;
    draw(0, 0, 7, (hud_state_t){.zoom_buttons = true}, 240, 135);
    size_t panels = 0;
    for (size_t i = 0; i < fakes.draw_count; ++i) {
        if (fakes.draws[i].kind != FAKE_ROUND_RECT) continue;
        panels++;
        CHECK_EQ(fakes.draws[i].color, BRUCE_COLOR_BLACK);
    }
    CHECK(panels >= 4u);
    const fake_draw_t *credit = fakes__find_string("(c) OpenStreetMap");
    CHECK(credit != NULL && credit->color == BRUCE_COLOR_BLACK);
    fakes.epaper = false;
    fakes__reset();
    draw(0, 0, 7, (hud_state_t){0}, 240, 135);
    CHECK(fakes__count(FAKE_ROUND_RECT) > 0 && fakes.draws[0].color != BRUCE_COLOR_BLACK);
}

static void ui_scale_sizes_labels_and_keeps_touch_targets_separate(void) {
    fakes.ui_scale = 2;
    hud_state_t state = {.zoom_buttons = true, .menu_button = true, .locate_button = true};
    draw(0, 0, 15, state, 240, 135);
    const fake_draw_t *search = fakes__find_string("Search");
    const fake_draw_t *plus = fakes__find_icon("plus");
    CHECK(search != NULL && search->h == 16);
    hud_rect_t in = hud__button_rect(HUD_BUTTON_ZOOM_IN, 240, 135);
    hud_rect_t menu = hud__button_rect(HUD_BUTTON_MENU, 240, 135);
    CHECK(menu.x >= 0 && menu.x + menu.w <= in.x);
    CHECK(plus != NULL && plus->w > 20 && plus->y >= in.y && plus->y + plus->h <= in.y + in.h);
    CHECK(in.y + in.h <= 135);
}

static void ui_scale_enlarges_controls_and_markers(void) {
    fakes.ui_scale = 3;
    hud_state_t state = {.zoom_buttons = true, .locate_button = true, .turn_buttons = true, .pin = true};
    draw(0, 0, 15, state, 800, 480);
    const fake_draw_t *zoom = fakes__find_icon("plus");
    const fake_draw_t *locate = fakes__find_icon("crosshairs");
    const fake_draw_t *turn = fakes__find_icon("arrow-left-bold");
    const fake_draw_t *pin = fakes__find_icon("map-marker");
    const fake_draw_t *search = fakes__find_icon("magnify");
    CHECK(zoom != NULL && zoom->w == 60);
    CHECK(locate != NULL && locate->w == 60);
    CHECK(turn != NULL && turn->w == 60);
    CHECK(pin != NULL && pin->w == 72);
    CHECK(search != NULL && search->w == 36);
}

static void ui_scale_is_limited_by_the_viewport(void) {
    fakes.ui_scale = 4;
    draw(0, 0, 15, (hud_state_t){0}, 240, 135);
    const fake_draw_t *zoom = fakes__find_string("z15");
    CHECK(zoom != NULL && zoom->h == 16);
    fakes__reset();
    fakes.ui_scale = 4;
    draw(0, 0, 15, (hud_state_t){0}, 480, 320);
    zoom = fakes__find_string("z15");
    CHECK(zoom != NULL && zoom->h == 32);
}

SUITE(hud_tests,
      TEST(ui_scale_sizes_labels_and_keeps_touch_targets_separate),
      TEST(ui_scale_enlarges_controls_and_markers),
      TEST(ui_scale_is_limited_by_the_viewport),
      TEST(epaper_panels_are_black),
      TEST(shows_centre_coordinates),
      TEST(negative_coordinates_keep_sign),
      TEST(shows_zoom_and_nav_mode_icon),
      TEST(zoom_buttons_only_when_enabled),
      TEST(status_and_hint_show_icons),
      TEST(search_box_fills_top_row_before_zoom),
      TEST(search_box_shows_place_name_cut_to_fit),
      TEST(scale_bar_picks_round_distance),
      TEST(shows_attribution_and_status),
      TEST(hint_is_centred_on_bottom_edge),
      TEST(pin_tip_marks_the_place),
      TEST(me_dot_marks_gps_position),
      TEST(locate_button_bottom_right_shows_fix),
      TEST(gps_status_clear_of_buttons),
      TEST(speed_box_bottom_left_above_scale),
      TEST(banner_replaces_search_and_route_is_drawn))
