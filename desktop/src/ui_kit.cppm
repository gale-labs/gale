export module gale.desktop.kit;

import std;
import huxerui;

using namespace huxerui;

// ── design system ───────────────────────────────────────────────────────────
//
// Swiss Minimalist Bento: calm cool-neutral surfaces, crisp hairline borders,
// a single blue accent, generous rounded cards, and clear typographic
// hierarchy.

export Color withAlpha(Color color, float alpha) {
    color.alpha = alpha;
    return color;
}

export Color outlineSubtle(const ThemeSpec &theme) {
    return withAlpha(theme.colors.outline, theme.brightness == ThemeBrightness::Dark ? 0.52F : 0.58F);
}

export ThemeSpec md3(bool dark) {
    ThemeSpec theme = dark ? MaterialDarkThemeSpec() : MaterialLightThemeSpec();
    if (dark) {
        theme.colors.primary = Color::Rgb(96, 165, 250);
        theme.colors.on_primary = Color::Rgb(11, 18, 33);
        theme.colors.primary_container = Color::Rgb(30, 58, 95);
        theme.colors.on_primary_container = Color::Rgb(219, 234, 254);
        theme.colors.secondary = Color::Rgb(148, 163, 184);
        theme.colors.on_secondary = Color::Rgb(15, 23, 42);
        theme.colors.secondary_container = Color::Rgb(30, 41, 59);
        theme.colors.on_secondary_container = Color::Rgb(226, 232, 240);
        theme.colors.tertiary_container = Color::Rgb(59, 39, 94);
        theme.colors.on_tertiary_container = Color::Rgb(233, 213, 255);
        theme.colors.background = Color::Rgb(11, 15, 25);
        theme.colors.surface = Color::Rgb(11, 15, 25);
        theme.colors.surface_container_low = Color::Rgb(18, 24, 38);
        theme.colors.surface_container = Color::Rgb(25, 33, 50);
        theme.colors.surface_container_high = Color::Rgb(31, 41, 61);
        theme.colors.surface_container_highest = Color::Rgb(43, 55, 82);
        theme.colors.on_surface = Color::Rgb(248, 250, 252);
        theme.colors.on_surface_variant = Color::Rgb(148, 163, 184);
        theme.colors.outline = Color::Rgb(51, 65, 85);
        theme.colors.inverse_surface = Color::Rgb(226, 232, 240);
        theme.colors.inverse_on_surface = Color::Rgb(15, 23, 42);
        theme.colors.error = Color::Rgb(252, 165, 165);
        theme.colors.scrim = Color::Rgb(0, 0, 0, 0.58F);
    } else {
        theme.colors.primary = Color::Rgb(37, 99, 235);
        theme.colors.on_primary = Color::White();
        theme.colors.primary_container = Color::Rgb(219, 234, 254);
        theme.colors.on_primary_container = Color::Rgb(30, 58, 138);
        theme.colors.secondary = Color::Rgb(71, 85, 105);
        theme.colors.on_secondary = Color::White();
        theme.colors.secondary_container = Color::Rgb(226, 232, 240);
        theme.colors.on_secondary_container = Color::Rgb(30, 41, 59);
        theme.colors.tertiary_container = Color::Rgb(237, 233, 254);
        theme.colors.on_tertiary_container = Color::Rgb(76, 29, 149);
        theme.colors.background = Color::Rgb(245, 247, 251);
        theme.colors.surface = Color::Rgb(245, 247, 251);
        theme.colors.surface_container_low = Color::White();
        theme.colors.surface_container = Color::Rgb(238, 242, 248);
        theme.colors.surface_container_high = Color::Rgb(228, 234, 244);
        theme.colors.surface_container_highest = Color::Rgb(215, 223, 238);
        theme.colors.on_surface = Color::Rgb(15, 23, 42);
        theme.colors.on_surface_variant = Color::Rgb(71, 85, 105);
        theme.colors.outline = Color::Rgb(203, 213, 225);
        theme.colors.inverse_surface = Color::Rgb(30, 41, 59);
        theme.colors.inverse_on_surface = Color::Rgb(248, 250, 252);
        theme.colors.error = Color::Rgb(220, 38, 38);
        theme.colors.scrim = Color::Rgb(15, 23, 42, 0.36F);
    }
    theme.shapes = {.extra_small = 6.0F, .small = 10.0F, .medium = 12.0F, .large = 16.0F,
                    .extra_large = 22.0F, .full = 10000.0F};
    theme.typography = {.body_large = 15.0F, .body_medium = 14.0F, .body_small = 12.0F,
                        .label_large = 13.5F, .title_large = 20.0F, .headline_small = 24.0F,
                        .family = FontFamily::System()};
    theme.spacing = {.extra_small = 4.0F, .small = 8.0F, .medium = 14.0F, .large = 20.0F,
                     .extra_large = 28.0F};
    theme.elevation = {.low = 1.0F, .medium = 2.0F, .high = 4.0F};
    return theme;
}

export Indication md3Indication(Color color, const ThemeSpec &theme) {
    Color hover = color;
    hover.alpha *= 0.08F;
    Color press = color;
    press.alpha *= 0.12F;
    return {
        .hover = IndicationLayer{
            .fill = hover,
            .enter = TweenSpec{.duration = theme.motion.fast, .easing = Easing::EaseOut},
            .exit = TweenSpec{.duration = theme.motion.normal, .easing = Easing::EaseOut},
        },
        .ripple = RippleEffect{
            .color = press,
            .expansion = TweenSpec{.duration = theme.motion.slow, .easing = Easing::Linear},
            .fade_out = TweenSpec{.duration = theme.motion.normal, .easing = Easing::Linear},
        },
    };
}

IconButtonStyle makeIconBtnStyle(const ThemeSpec &theme, float icon_size, float hit_size,
                                 float state_size) {
    Color disabled_fg = theme.colors.on_surface;
    disabled_fg.alpha *= 0.38F;
    IconButtonStyle style = IconButtonStyle::Default();
    style.normal.foreground = theme.colors.on_surface_variant;
    style.normal.corner_radii = CornerRadii{state_size / 2.0F};
    style.disabled.foreground = disabled_fg;
    style.icon_size = icon_size;
    style.minimum_interactive_size = hit_size;
    style.state_layer_size = state_size;
    style.indication = md3Indication(theme.colors.on_surface_variant, theme);
    return style;
}

export ThemeDefinition md3Definition(bool dark) {
    const ThemeSpec theme = md3(dark);
    ThemeDefinition def = MaterialThemeDefinition(theme);
    const Color soft_outline = outlineSubtle(theme);
    Color disabled_bg = theme.colors.on_surface;
    disabled_bg.alpha *= 0.10F;
    Color disabled_fg = theme.colors.on_surface;
    disabled_fg.alpha *= 0.38F;

    ButtonStyle primary_btn;
    primary_btn.normal = {
        .background = theme.colors.primary,
        .corner_radii = CornerRadii{20.0F},
    };
    primary_btn.disabled = {
        .background = disabled_bg,
        .foreground = disabled_fg,
    };
    primary_btn.label_style = TextStyle{
        Font::FromFamily(theme.typography.family, 13.5F).WithWeight(FontWeight::Medium),
        theme.colors.on_primary};
    primary_btn.padding = EdgeInsets::Symmetric(18.0F, 8.0F);
    primary_btn.minimum_width = 0.0F;
    primary_btn.minimum_height = 36.0F;
    primary_btn.indication = md3Indication(theme.colors.on_primary, theme);
    def.Set(primary_btn);

    def.Set(makeIconBtnStyle(theme, 24.0F, 40.0F, 36.0F));

    TextFieldStyle tf = TextFieldStyle::Default();
    tf.variant = TextFieldVariant::Outlined;
    tf.outlined.background = theme.colors.surface_container_low;
    tf.outlined.disabled_background = withAlpha(theme.colors.on_surface, 0.04F);
    tf.outlined.border = soft_outline;
    tf.outlined.hovered_border = theme.colors.on_surface_variant;
    tf.outlined.focused_border = theme.colors.primary;
    tf.outlined.disabled_border = withAlpha(theme.colors.on_surface, 0.12F);
    tf.outlined.corner_radii = CornerRadii{10.0F};
    tf.outlined.minimum_height = 42.0F;
    tf.filled.background = theme.colors.surface_container;
    tf.filled.border = soft_outline;
    tf.filled.hovered_border = theme.colors.on_surface_variant;
    tf.filled.focused_border = theme.colors.primary;
    tf.filled.corner_radii = CornerRadii::Top(10.0F);
    tf.filled.minimum_height = 42.0F;
    tf.text_style = TextStyle{Font::FromFamily(theme.typography.family, 14.0F),
                              theme.colors.on_surface};
    tf.label_style = TextStyle{Font::FromFamily(theme.typography.family, 13.5F),
                               theme.colors.on_surface_variant};
    tf.floating_label_style = TextStyle{Font::FromFamily(theme.typography.family, 12.0F),
                                        theme.colors.on_surface_variant};
    tf.placeholder_style = TextStyle{Font::FromFamily(theme.typography.family, 13.5F),
                                     theme.colors.on_surface_variant};
    tf.disabled_text = disabled_fg;
    tf.disabled_label = disabled_fg;
    tf.error_label = theme.colors.error;
    tf.disabled_placeholder = disabled_fg;
    tf.disabled_supporting_text = disabled_fg;
    tf.leading_icon = theme.colors.on_surface_variant;
    tf.focused_leading_icon = theme.colors.on_surface_variant;
    tf.disabled_leading_icon = disabled_fg;
    tf.error_leading_icon = theme.colors.error;
    tf.trailing_icon = theme.colors.on_surface_variant;
    tf.focused_trailing_icon = theme.colors.on_surface_variant;
    tf.disabled_trailing_icon = disabled_fg;
    tf.error_trailing_icon = theme.colors.error;
    tf.padding = EdgeInsets::Symmetric(12.0F, 9.0F);
    tf.leading_icon_size = 24.0F;
    tf.trailing_icon_size = 24.0F;
    tf.focused_label = theme.colors.primary;
    tf.caret = theme.colors.primary;
    tf.error_caret = theme.colors.error;
    tf.composition = theme.colors.primary;
    tf.validation_error = theme.colors.error;
    tf.validation_text_style =
        TextStyle{Font::FromFamily(theme.typography.family, 12.0F), theme.colors.error};
    tf.selection = withAlpha(theme.colors.primary, 0.28F);
    def.Set(tf);

    SelectStyle sel = SelectStyle::Default();
    sel.background = theme.colors.surface_container_low;
    sel.foreground = theme.colors.on_surface;
    sel.border = Border{soft_outline, 1.0F};
    sel.indicator = theme.colors.on_surface_variant;
    sel.popup_surface = {
        .background = theme.colors.surface_container_high,
        .border = Border{soft_outline, 1.0F},
        .corner_radii = CornerRadii{12.0F},
        .shadow = Shadow{Color::Rgb(0, 0, 0, dark ? 0.36F : 0.14F), {0.0F, 4.0F}, 12.0F, 0.0F},
    };
    sel.active_item_background = withAlpha(theme.colors.primary, 0.08F);
    sel.selected_item_background = withAlpha(theme.colors.primary, 0.14F);
    sel.validation_error = theme.colors.error;
    sel.validation_text_style =
        TextStyle{Font::FromFamily(theme.typography.family, 12.0F), theme.colors.error};
    sel.corner_radii = CornerRadii{10.0F};
    sel.minimum_height = 42.0F;
    sel.minimum_item_height = 38.0F;
    sel.trigger_padding = EdgeInsets::Symmetric(12.0F, 8.0F);
    sel.item_padding = EdgeInsets::Symmetric(12.0F, 8.0F);
    sel.indication = md3Indication(theme.colors.on_surface, theme);
    sel.item_indication = md3Indication(theme.colors.on_surface, theme);
    def.Set(sel);

    ProgressBarStyle pb = ProgressBarStyle::Default();
    pb.height = 6.0F;
    pb.corner_radius = 3.0F;
    pb.track_color = theme.colors.surface_container_highest;
    pb.indicator = theme.colors.primary;
    pb.track_gap = 0.0F;
    pb.stop_indicator_size = 0.0F;
    def.Set(pb);

    TabsStyle tabs = TabsStyle::Default();
    tabs.background = Color::Transparent();
    tabs.label_style = TextStyle{
        Font::FromFamily(theme.typography.family, 13.5F).WithWeight(FontWeight::Medium),
        theme.colors.on_surface_variant};
    tabs.selected_label = theme.colors.primary;
    tabs.disabled_label = disabled_fg;
    tabs.indicator = theme.colors.primary;
    tabs.indicator_sizing = TabIndicatorSizing::Content;
    tabs.indicator_min_width = 32.0F;
    tabs.indicator_height = 3.0F;
    tabs.indicator_corner_radius = 2.0F;
    tabs.divider_color = soft_outline;
    tabs.divider_height = 1.0F;
    tabs.minimum_height = 44.0F;
    tabs.expand_items = true;
    tabs.indicator_motion = TweenSpec{.duration = 0.06};
    tabs.indication = md3Indication(theme.colors.primary, theme);
    def.Set(tabs);

    SegmentedButtonStyle seg = SegmentedButtonStyle::Default();
    seg.background = Color::Transparent();
    seg.selected_background = theme.colors.secondary_container;
    seg.label_style = TextStyle{Font::FromFamily(theme.typography.family, 13.0F),
                                theme.colors.on_surface_variant};
    seg.selected_label = theme.colors.on_secondary_container;
    seg.border = Border{soft_outline, 1.0F};
    seg.selected_border = Border{soft_outline, 1.0F};
    seg.padding = EdgeInsets::Symmetric(14.0F, 7.0F);
    seg.minimum_height = 36.0F;
    seg.corner_radii = CornerRadii{18.0F};
    seg.indication = md3Indication(theme.colors.on_surface, theme);
    seg.selected_indication = md3Indication(theme.colors.on_secondary_container, theme);
    def.Set(seg);

    ChipStyle chip = ChipStyle::Default();
    chip.normal = {
        .background = Color::Transparent(),
        .border = Border{soft_outline, 1.0F},
        .corner_radii = CornerRadii{15.0F},
    };
    chip.selected = {
        .background = theme.colors.secondary_container,
        .foreground = theme.colors.on_secondary_container,
        .border = Border{Color::Transparent(), 0.0F},
    };
    chip.disabled = {
        .background = Color::Transparent(),
        .foreground = disabled_fg,
        .border = Border{withAlpha(theme.colors.on_surface, 0.12F), 1.0F},
    };
    chip.disabled_selected = {
        .background = disabled_bg,
        .foreground = disabled_fg,
        .border = Border{Color::Transparent(), 0.0F},
    };
    chip.label_style = TextStyle{Font::FromFamily(theme.typography.family, 12.5F),
                                 theme.colors.on_surface_variant};
    chip.padding = EdgeInsets::Symmetric(12.0F, 5.0F);
    chip.minimum_height = 30.0F;
    chip.indication = md3Indication(theme.colors.on_surface_variant, theme);
    chip.selected_indication = md3Indication(theme.colors.on_secondary_container, theme);
    def.Set(chip);

    NavigationPaneStyle nav = NavigationPaneStyle::Default();
    nav.surface = {.background = theme.colors.surface_container_low};
    nav.label_style = TextStyle{
        Font::FromFamily(theme.typography.family, 13.5F).WithWeight(FontWeight::Medium),
        theme.colors.on_surface_variant};
    nav.selected_content = theme.colors.on_primary_container;
    nav.disabled_content = disabled_fg;
    nav.indicator = theme.colors.primary_container;
    nav.item_margin = EdgeInsets::Symmetric(0.0F, 2.0F);
    nav.item_padding = EdgeInsets::Symmetric(14.0F, 0.0F);
    nav.expanded_min_width = 196.0F;
    nav.item_height = 44.0F;
    nav.icon_size = 24.0F;
    nav.icon_spacing = 10.0F;
    nav.indicator_corner_radius = theme.shapes.full;
    nav.indication = md3Indication(theme.colors.on_primary_container, theme);
    def.Set(nav);

    DividerStyle div = DividerStyle::Default();
    div.color = soft_outline;
    div.thickness = 1.0F;
    def.Set(div);

    SwitchStyle sw = SwitchStyle::Default();
    sw.unchecked_track = withAlpha(theme.colors.on_surface_variant, dark ? 0.38F : 0.28F);
    sw.checked_track = theme.colors.primary;
    sw.unchecked_thumb = dark ? Color::Rgb(226, 232, 240) : Color::White();
    sw.checked_thumb = theme.colors.on_primary;
    sw.disabled_unchecked_track = withAlpha(theme.colors.on_surface, 0.12F);
    sw.disabled_checked_track = withAlpha(theme.colors.on_surface, 0.16F);
    sw.disabled_unchecked_thumb = disabled_fg;
    sw.disabled_checked_thumb = disabled_fg;
    def.Set(sw);

    return def;
}

// ── semantic status tones ───────────────────────────────────────────────────

export struct Tone {
    Color fg;
    Color bg;
};

export enum class ToneRole { Ok, Warn, Error, Info, Neutral };

export Tone toneOf(const ThemeSpec &theme, ToneRole role) {
    const bool dark = theme.brightness == ThemeBrightness::Dark;
    switch (role) {
        case ToneRole::Ok:
            return dark ? Tone{Color::Rgb(110, 231, 183), Color::Rgb(17, 56, 43)}
                        : Tone{Color::Rgb(4, 120, 87), Color::Rgb(220, 252, 231)};
        case ToneRole::Warn:
            return dark ? Tone{Color::Rgb(252, 211, 77), Color::Rgb(59, 41, 14)}
                        : Tone{Color::Rgb(180, 83, 9), Color::Rgb(254, 243, 199)};
        case ToneRole::Error:
            return dark ? Tone{Color::Rgb(253, 164, 175), Color::Rgb(67, 22, 32)}
                        : Tone{Color::Rgb(190, 18, 60), Color::Rgb(255, 228, 230)};
        case ToneRole::Info:
            return dark ? Tone{Color::Rgb(147, 197, 253), Color::Rgb(30, 58, 95)}
                        : Tone{Color::Rgb(37, 99, 235), Color::Rgb(219, 234, 254)};
        case ToneRole::Neutral:
        default:
            return dark ? Tone{Color::Rgb(203, 213, 225), Color::Rgb(30, 41, 59)}
                        : Tone{Color::Rgb(71, 85, 105), Color::Rgb(238, 242, 248)};
    }
}

// ── icons ───────────────────────────────────────────────────────────────────
//
// One 24dp line family, recorded once per process. The strokes are white and
// every use tints them, because a VectorAsset bakes its brush at creation time
// and a theme switch would otherwise leave the icons the old colour.

export enum class Ico {
    Logo, Overview, Providers, Routes, Logs, Plugins, Settings, Refresh, Copy, Check, Plus, Edit,
    Trash, Probe, Search, Pause, Play, Download, Upload, Key, Eye, EyeOff, Sun, Moon, Globe, Power,
    Sliders, ExternalLink, ChevronDown, ChevronRight, ChevronLeft, ArrowUp, ArrowDown, ArrowRight,
    Sparkles, Alert, Info, Database, Activity, Shield, X, Terminal, Rocket, Layers, Count,
};

namespace {
void circleAt(Path &path, float cx, float cy, float r) {
    path.MoveTo({cx + r, cy})
        .ArcTo({r, r}, 0.0F, ArcSize::Large, ArcDirection::Clockwise, {cx - r, cy})
        .ArcTo({r, r}, 0.0F, ArcSize::Large, ArcDirection::Clockwise, {cx + r, cy});
}

void dotAt(Path &path, float x, float y) {
    circleAt(path, x, y, 0.85F);
}

const std::function<void(Path &)> &shape(Ico which) {
    static const std::array<std::function<void(Path &)>, static_cast<std::size_t>(Ico::Count)> all =
        [] {
            std::array<std::function<void(Path &)>, static_cast<std::size_t>(Ico::Count)> out{};
            out[static_cast<std::size_t>(Ico::Logo)] = [](Path &p) {
                p.MoveTo({3.0F, 11.0F}).LineTo({8.0F, 11.0F})
                    .QuadraticTo({11.0F, 11.0F}, {15.0F, 7.0F}).LineTo({20.0F, 9.0F});
                p.MoveTo({3.0F, 14.0F}).LineTo({8.0F, 14.0F})
                    .QuadraticTo({11.0F, 14.0F}, {15.0F, 17.0F})
                    .LineTo({20.0F, 12.0F}).LineTo({15.0F, 12.0F});
            };
            out[static_cast<std::size_t>(Ico::Overview)] = [](Path &p) {
                p.MoveTo({4.0F, 4.0F}).LineTo({10.5F, 4.0F}).LineTo({10.5F, 10.5F}).LineTo({4.0F, 10.5F}).Close();
                p.MoveTo({13.5F, 4.0F}).LineTo({20.0F, 4.0F}).LineTo({20.0F, 10.5F}).LineTo({13.5F, 10.5F}).Close();
                p.MoveTo({4.0F, 13.5F}).LineTo({10.5F, 13.5F}).LineTo({10.5F, 20.0F}).LineTo({4.0F, 20.0F}).Close();
                p.MoveTo({13.5F, 13.5F}).LineTo({20.0F, 13.5F}).LineTo({20.0F, 20.0F}).LineTo({13.5F, 20.0F}).Close();
            };
            out[static_cast<std::size_t>(Ico::Providers)] = [](Path &p) {
                p.MoveTo({4.0F, 4.5F}).LineTo({20.0F, 4.5F}).LineTo({20.0F, 10.0F}).LineTo({4.0F, 10.0F}).Close();
                p.MoveTo({4.0F, 14.0F}).LineTo({20.0F, 14.0F}).LineTo({20.0F, 19.5F}).LineTo({4.0F, 19.5F}).Close();
                p.MoveTo({7.5F, 7.25F}).LineTo({9.5F, 7.25F});
                p.MoveTo({7.5F, 16.75F}).LineTo({9.5F, 16.75F});
            };
            out[static_cast<std::size_t>(Ico::Routes)] = [](Path &p) {
                p.MoveTo({7.0F, 7.2F}).LineTo({7.0F, 16.8F});
                circleAt(p, 7.0F, 5.2F, 2.0F);
                circleAt(p, 7.0F, 18.8F, 2.0F);
                circleAt(p, 17.5F, 6.2F, 2.0F);
                p.MoveTo({7.0F, 15.0F}).QuadraticTo({17.5F, 14.5F}, {17.5F, 8.2F});
            };
            out[static_cast<std::size_t>(Ico::Logs)] = [](Path &p) {
                p.MoveTo({5.0F, 3.5F}).LineTo({19.0F, 3.5F}).LineTo({19.0F, 20.5F}).LineTo({5.0F, 20.5F}).Close();
                p.MoveTo({8.5F, 8.5F}).LineTo({15.5F, 8.5F});
                p.MoveTo({8.5F, 12.5F}).LineTo({15.5F, 12.5F});
                p.MoveTo({8.5F, 16.5F}).LineTo({12.5F, 16.5F});
            };
            out[static_cast<std::size_t>(Ico::Plugins)] = [](Path &p) {
                p.MoveTo({9.0F, 3.5F}).LineTo({9.0F, 9.0F}).MoveTo({15.0F, 3.5F}).LineTo({15.0F, 9.0F})
                    .MoveTo({6.0F, 9.0F}).LineTo({18.0F, 9.0F}).LineTo({18.0F, 14.5F})
                    .QuadraticTo({18.0F, 20.5F}, {12.0F, 20.5F}).QuadraticTo({6.0F, 20.5F}, {6.0F, 14.5F})
                    .Close();
            };
            out[static_cast<std::size_t>(Ico::Settings)] = [](Path &p) {
                p.MoveTo({4.0F, 7.5F}).LineTo({7.0F, 7.5F}).MoveTo({11.0F, 7.5F}).LineTo({20.0F, 7.5F});
                circleAt(p, 9.0F, 7.5F, 2.0F);
                p.MoveTo({4.0F, 16.5F}).LineTo({13.0F, 16.5F}).MoveTo({17.0F, 16.5F}).LineTo({20.0F, 16.5F});
                circleAt(p, 15.0F, 16.5F, 2.0F);
            };
            out[static_cast<std::size_t>(Ico::Refresh)] = [](Path &p) {
                p.MoveTo({20.0F, 12.0F}).ArcTo({8.0F, 8.0F}, 0.0F, ArcSize::Large,
                                                ArcDirection::Clockwise, {4.0F, 12.0F});
                p.MoveTo({4.0F, 12.0F}).LineTo({4.0F, 6.5F}).MoveTo({4.0F, 12.0F}).LineTo({9.5F, 12.0F});
            };
            out[static_cast<std::size_t>(Ico::Copy)] = [](Path &p) {
                p.MoveTo({9.0F, 9.0F}).LineTo({19.0F, 9.0F}).LineTo({19.0F, 20.0F}).LineTo({9.0F, 20.0F}).Close();
                p.MoveTo({15.0F, 9.0F}).LineTo({15.0F, 4.0F}).LineTo({5.0F, 4.0F}).LineTo({5.0F, 15.0F})
                    .LineTo({9.0F, 15.0F});
            };
            out[static_cast<std::size_t>(Ico::Check)] = [](Path &p) {
                p.MoveTo({4.5F, 12.5F}).LineTo({9.5F, 17.5F}).LineTo({19.5F, 6.5F});
            };
            out[static_cast<std::size_t>(Ico::Plus)] = [](Path &p) {
                p.MoveTo({12.0F, 5.0F}).LineTo({12.0F, 19.0F}).MoveTo({5.0F, 12.0F}).LineTo({19.0F, 12.0F});
            };
            out[static_cast<std::size_t>(Ico::Edit)] = [](Path &p) {
                p.MoveTo({4.0F, 20.0F}).LineTo({4.0F, 15.5F}).LineTo({15.5F, 4.0F}).LineTo({20.0F, 8.5F})
                    .LineTo({8.5F, 20.0F}).Close();
            };
            out[static_cast<std::size_t>(Ico::Trash)] = [](Path &p) {
                p.MoveTo({4.0F, 7.0F}).LineTo({20.0F, 7.0F}).MoveTo({9.0F, 7.0F}).LineTo({9.0F, 4.0F})
                    .LineTo({15.0F, 4.0F}).LineTo({15.0F, 7.0F});
                p.MoveTo({6.0F, 7.0F}).LineTo({7.0F, 20.0F}).LineTo({17.0F, 20.0F}).LineTo({18.0F, 7.0F});
            };
            out[static_cast<std::size_t>(Ico::Probe)] = [](Path &p) {
                p.MoveTo({12.0F, 3.0F}).LineTo({12.0F, 8.0F}).MoveTo({12.0F, 16.0F}).LineTo({12.0F, 21.0F})
                    .MoveTo({3.0F, 12.0F}).LineTo({8.0F, 12.0F}).MoveTo({16.0F, 12.0F}).LineTo({21.0F, 12.0F});
                p.MoveTo({16.0F, 8.0F}).LineTo({16.0F, 16.0F}).LineTo({8.0F, 16.0F}).LineTo({8.0F, 8.0F}).Close();
            };
            out[static_cast<std::size_t>(Ico::Search)] = [](Path &p) {
                p.MoveTo({17.0F, 10.5F}).ArcTo({7.0F, 7.0F}, 0.0F, ArcSize::Large,
                                                ArcDirection::Clockwise, {3.0F, 10.5F});
                p.MoveTo({3.0F, 10.5F}).ArcTo({7.0F, 7.0F}, 0.0F, ArcSize::Large,
                                               ArcDirection::Clockwise, {17.0F, 10.5F});
                p.MoveTo({15.5F, 15.5F}).LineTo({21.0F, 21.0F});
            };
            out[static_cast<std::size_t>(Ico::Pause)] = [](Path &p) {
                p.MoveTo({9.0F, 5.0F}).LineTo({9.0F, 19.0F}).MoveTo({15.0F, 5.0F}).LineTo({15.0F, 19.0F});
            };
            out[static_cast<std::size_t>(Ico::Play)] = [](Path &p) {
                p.MoveTo({7.0F, 4.5F}).LineTo({19.0F, 12.0F}).LineTo({7.0F, 19.5F}).Close();
            };
            out[static_cast<std::size_t>(Ico::Download)] = [](Path &p) {
                p.MoveTo({12.0F, 3.5F}).LineTo({12.0F, 15.0F}).MoveTo({7.5F, 10.5F}).LineTo({12.0F, 15.0F})
                    .LineTo({16.5F, 10.5F});
                p.MoveTo({4.0F, 20.0F}).LineTo({20.0F, 20.0F});
            };
            out[static_cast<std::size_t>(Ico::Upload)] = [](Path &p) {
                p.MoveTo({12.0F, 15.0F}).LineTo({12.0F, 3.5F}).MoveTo({7.5F, 8.0F}).LineTo({12.0F, 3.5F})
                    .LineTo({16.5F, 8.0F});
                p.MoveTo({4.0F, 20.0F}).LineTo({20.0F, 20.0F});
            };
            out[static_cast<std::size_t>(Ico::Key)] = [](Path &p) {
                p.MoveTo({14.0F, 10.0F}).ArcTo({4.0F, 4.0F}, 0.0F, ArcSize::Large,
                                                ArcDirection::Clockwise, {6.0F, 10.0F});
                p.MoveTo({6.0F, 10.0F}).ArcTo({4.0F, 4.0F}, 0.0F, ArcSize::Large,
                                               ArcDirection::Clockwise, {14.0F, 10.0F});
                p.MoveTo({13.0F, 13.0F}).LineTo({20.5F, 20.5F}).MoveTo({17.5F, 17.5F}).LineTo({15.5F, 19.5F});
            };
            out[static_cast<std::size_t>(Ico::Eye)] = [](Path &p) {
                p.MoveTo({2.5F, 12.0F}).QuadraticTo({12.0F, 3.5F}, {21.5F, 12.0F})
                    .QuadraticTo({12.0F, 20.5F}, {2.5F, 12.0F}).Close();
                dotAt(p, 12.0F, 12.0F);
            };
            out[static_cast<std::size_t>(Ico::EyeOff)] = [](Path &p) {
                p.MoveTo({3.0F, 12.0F}).QuadraticTo({12.0F, 4.5F}, {21.0F, 12.0F});
                p.MoveTo({3.5F, 20.5F}).LineTo({20.5F, 3.5F});
            };
            out[static_cast<std::size_t>(Ico::Sun)] = [](Path &p) {
                p.MoveTo({17.0F, 12.0F}).ArcTo({5.0F, 5.0F}, 0.0F, ArcSize::Large,
                                                ArcDirection::Clockwise, {7.0F, 12.0F});
                p.MoveTo({7.0F, 12.0F}).ArcTo({5.0F, 5.0F}, 0.0F, ArcSize::Large,
                                               ArcDirection::Clockwise, {17.0F, 12.0F});
                p.MoveTo({12.0F, 2.5F}).LineTo({12.0F, 5.0F}).MoveTo({12.0F, 19.0F}).LineTo({12.0F, 21.5F})
                    .MoveTo({2.5F, 12.0F}).LineTo({5.0F, 12.0F}).MoveTo({19.0F, 12.0F}).LineTo({21.5F, 12.0F});
            };
            out[static_cast<std::size_t>(Ico::Moon)] = [](Path &p) {
                p.MoveTo({20.0F, 14.5F}).QuadraticTo({9.5F, 20.0F}, {4.5F, 9.5F})
                    .QuadraticTo({9.0F, 4.0F}, {13.0F, 4.0F}).QuadraticTo({9.5F, 11.0F}, {20.0F, 14.5F})
                    .Close();
            };
            out[static_cast<std::size_t>(Ico::Globe)] = [](Path &p) {
                p.MoveTo({20.0F, 12.0F}).ArcTo({8.0F, 8.0F}, 0.0F, ArcSize::Large,
                                                ArcDirection::Clockwise, {4.0F, 12.0F});
                p.MoveTo({4.0F, 12.0F}).ArcTo({8.0F, 8.0F}, 0.0F, ArcSize::Large,
                                               ArcDirection::Clockwise, {20.0F, 12.0F});
                p.MoveTo({12.0F, 4.0F}).QuadraticTo({6.5F, 12.0F}, {12.0F, 20.0F})
                    .QuadraticTo({17.5F, 12.0F}, {12.0F, 4.0F});
                p.MoveTo({4.5F, 12.0F}).LineTo({19.5F, 12.0F});
            };
            out[static_cast<std::size_t>(Ico::Power)] = [](Path &p) {
                p.MoveTo({17.3F, 7.7F})
                    .ArcTo({7.5F, 7.5F}, 0.0F, ArcSize::Large, ArcDirection::Clockwise, {6.7F, 7.7F});
                p.MoveTo({12.0F, 3.0F}).LineTo({12.0F, 11.5F});
            };
            out[static_cast<std::size_t>(Ico::Sliders)] = [](Path &p) {
                p.MoveTo({5.5F, 4.0F}).LineTo({5.5F, 7.0F}).MoveTo({5.5F, 11.0F}).LineTo({5.5F, 20.0F});
                circleAt(p, 5.5F, 9.0F, 2.0F);
                p.MoveTo({12.0F, 4.0F}).LineTo({12.0F, 13.0F}).MoveTo({12.0F, 17.0F}).LineTo({12.0F, 20.0F});
                circleAt(p, 12.0F, 15.0F, 2.0F);
                p.MoveTo({18.5F, 4.0F}).LineTo({18.5F, 6.5F}).MoveTo({18.5F, 10.5F}).LineTo({18.5F, 20.0F});
                circleAt(p, 18.5F, 8.5F, 2.0F);
            };
            out[static_cast<std::size_t>(Ico::ExternalLink)] = [](Path &p) {
                p.MoveTo({13.0F, 4.0F}).LineTo({20.0F, 4.0F}).LineTo({20.0F, 11.0F});
                p.MoveTo({20.0F, 4.0F}).LineTo({11.0F, 13.0F});
                p.MoveTo({18.0F, 14.5F}).LineTo({18.0F, 20.0F}).LineTo({4.0F, 20.0F}).LineTo({4.0F, 6.0F})
                    .LineTo({9.5F, 6.0F});
            };
            out[static_cast<std::size_t>(Ico::ChevronDown)] = [](Path &p) {
                p.MoveTo({6.0F, 9.5F}).LineTo({12.0F, 15.5F}).LineTo({18.0F, 9.5F});
            };
            out[static_cast<std::size_t>(Ico::ChevronRight)] = [](Path &p) {
                p.MoveTo({9.5F, 6.0F}).LineTo({15.5F, 12.0F}).LineTo({9.5F, 18.0F});
            };
            out[static_cast<std::size_t>(Ico::ChevronLeft)] = [](Path &p) {
                p.MoveTo({14.5F, 6.0F}).LineTo({8.5F, 12.0F}).LineTo({14.5F, 18.0F});
            };
            out[static_cast<std::size_t>(Ico::ArrowUp)] = [](Path &p) {
                p.MoveTo({12.0F, 19.0F}).LineTo({12.0F, 5.0F}).MoveTo({6.0F, 11.0F}).LineTo({12.0F, 5.0F})
                    .LineTo({18.0F, 11.0F});
            };
            out[static_cast<std::size_t>(Ico::ArrowDown)] = [](Path &p) {
                p.MoveTo({12.0F, 5.0F}).LineTo({12.0F, 19.0F}).MoveTo({6.0F, 13.0F}).LineTo({12.0F, 19.0F})
                    .LineTo({18.0F, 13.0F});
            };
            out[static_cast<std::size_t>(Ico::ArrowRight)] = [](Path &p) {
                p.MoveTo({4.0F, 12.0F}).LineTo({19.0F, 12.0F}).MoveTo({13.5F, 6.5F}).LineTo({19.0F, 12.0F})
                    .LineTo({13.5F, 17.5F});
            };
            out[static_cast<std::size_t>(Ico::Sparkles)] = [](Path &p) {
                p.MoveTo({10.0F, 3.0F}).LineTo({12.0F, 8.0F}).LineTo({17.0F, 10.0F}).LineTo({12.0F, 12.0F})
                    .LineTo({10.0F, 17.0F}).LineTo({8.0F, 12.0F}).LineTo({3.0F, 10.0F}).LineTo({8.0F, 8.0F})
                    .Close();
                p.MoveTo({17.5F, 14.5F}).LineTo({18.5F, 17.5F}).LineTo({21.5F, 18.5F}).LineTo({18.5F, 19.5F})
                    .LineTo({17.5F, 22.5F}).LineTo({16.5F, 19.5F}).LineTo({13.5F, 18.5F}).LineTo({16.5F, 17.5F})
                    .Close();
            };
            out[static_cast<std::size_t>(Ico::Alert)] = [](Path &p) {
                p.MoveTo({12.0F, 3.0F}).LineTo({22.0F, 20.5F}).LineTo({2.0F, 20.5F}).Close();
                p.MoveTo({12.0F, 9.0F}).LineTo({12.0F, 14.5F});
                dotAt(p, 12.0F, 17.5F);
            };
            out[static_cast<std::size_t>(Ico::Info)] = [](Path &p) {
                p.MoveTo({20.0F, 12.0F}).ArcTo({8.0F, 8.0F}, 0.0F, ArcSize::Large,
                                                ArcDirection::Clockwise, {4.0F, 12.0F});
                p.MoveTo({4.0F, 12.0F}).ArcTo({8.0F, 8.0F}, 0.0F, ArcSize::Large,
                                               ArcDirection::Clockwise, {20.0F, 12.0F});
                p.MoveTo({12.0F, 11.0F}).LineTo({12.0F, 16.5F});
                dotAt(p, 12.0F, 7.5F);
            };
            out[static_cast<std::size_t>(Ico::Database)] = [](Path &p) {
                p.MoveTo({4.0F, 6.0F}).LineTo({4.0F, 18.0F}).QuadraticTo({12.0F, 22.0F}, {20.0F, 18.0F})
                    .LineTo({20.0F, 6.0F});
                p.MoveTo({4.0F, 6.0F}).QuadraticTo({12.0F, 10.0F}, {20.0F, 6.0F})
                    .QuadraticTo({12.0F, 2.0F}, {4.0F, 6.0F});
                p.MoveTo({4.0F, 12.0F}).QuadraticTo({12.0F, 16.0F}, {20.0F, 12.0F});
            };
            out[static_cast<std::size_t>(Ico::Activity)] = [](Path &p) {
                p.MoveTo({2.5F, 12.5F}).LineTo({7.0F, 12.5F}).LineTo({9.5F, 5.0F}).LineTo({14.0F, 19.0F})
                    .LineTo({16.5F, 12.5F}).LineTo({21.5F, 12.5F});
            };
            out[static_cast<std::size_t>(Ico::Shield)] = [](Path &p) {
                p.MoveTo({12.0F, 2.5F}).LineTo({20.0F, 6.0F}).LineTo({20.0F, 12.0F})
                    .QuadraticTo({20.0F, 19.0F}, {12.0F, 21.5F})
                    .QuadraticTo({4.0F, 19.0F}, {4.0F, 12.0F}).LineTo({4.0F, 6.0F}).Close();
            };
            out[static_cast<std::size_t>(Ico::X)] = [](Path &p) {
                p.MoveTo({6.0F, 6.0F}).LineTo({18.0F, 18.0F}).MoveTo({18.0F, 6.0F}).LineTo({6.0F, 18.0F});
            };
            out[static_cast<std::size_t>(Ico::Terminal)] = [](Path &p) {
                p.MoveTo({6.0F, 5.0F}).LineTo({18.0F, 5.0F})
                    .QuadraticTo({20.0F, 5.0F}, {20.0F, 7.0F})
                    .LineTo({20.0F, 17.0F})
                    .QuadraticTo({20.0F, 19.0F}, {18.0F, 19.0F})
                    .LineTo({6.0F, 19.0F})
                    .QuadraticTo({4.0F, 19.0F}, {4.0F, 17.0F})
                    .LineTo({4.0F, 7.0F})
                    .QuadraticTo({4.0F, 5.0F}, {6.0F, 5.0F}).Close();
                p.MoveTo({7.5F, 9.5F}).LineTo({11.0F, 12.0F}).LineTo({7.5F, 14.5F});
                p.MoveTo({12.5F, 15.0F}).LineTo({16.5F, 15.0F});
            };
            out[static_cast<std::size_t>(Ico::Rocket)] = [](Path &p) {
                p.MoveTo({12.0F, 2.5F})
                    .QuadraticTo({17.5F, 6.5F}, {17.5F, 12.5F})
                    .LineTo({17.5F, 16.5F}).LineTo({14.5F, 19.5F}).LineTo({14.5F, 14.5F});
                p.MoveTo({12.0F, 2.5F})
                    .QuadraticTo({6.5F, 6.5F}, {6.5F, 12.5F})
                    .LineTo({6.5F, 16.5F}).LineTo({9.5F, 19.5F}).LineTo({9.5F, 14.5F});
                p.MoveTo({14.5F, 19.5F}).LineTo({12.0F, 21.5F}).LineTo({9.5F, 19.5F});
                circleAt(p, 12.0F, 10.5F, 1.9F);
            };
            out[static_cast<std::size_t>(Ico::Layers)] = [](Path &p) {
                p.MoveTo({12.0F, 4.0F}).LineTo({21.0F, 8.5F}).LineTo({12.0F, 13.0F}).LineTo({3.0F, 8.5F}).Close();
                p.MoveTo({3.0F, 12.0F}).LineTo({12.0F, 16.5F}).LineTo({21.0F, 12.0F});
                p.MoveTo({3.0F, 15.5F}).LineTo({12.0F, 20.0F}).LineTo({21.0F, 15.5F});
            };
            return out;
        }();
    return all[static_cast<std::size_t>(which)];
}
} // namespace

// One 24dp asset per glyph, recorded once.
//
// shortcut: every glyph draws at its 24dp ink size; `glyph()`'s size argument
// only bounds the node, it does not scale the strokes. Assets built with a
// custom intrinsic size, a view-box/intrinsic pair, or a builder transform all
// painted nothing, so scaling stays out until the framework behaviour is known.
export const VectorAsset &icon(Ico which) {
    static const std::array<VectorAsset, static_cast<std::size_t>(Ico::Count)> all = [] {
        const auto draw_of = [](const std::function<void(Path &)> &draw) {
            return VectorAsset::Create({24.0F, 24.0F}, [draw](VectorBuilder &builder) {
                Path path;
                draw(path);
                builder.StrokePath(std::move(path), Color::White(),
                                   StrokeStyle{.width = 1.75F, .cap = StrokeCap::Round,
                                               .join = StrokeJoin::Round});
            });
        };
        std::array<VectorAsset, static_cast<std::size_t>(Ico::Count)> out{};
        for (std::size_t i = 0; i < static_cast<std::size_t>(Ico::Count); ++i) {
            out[i] = draw_of(shape(static_cast<Ico>(i)));
        }
        return out;
    }();
    return all[static_cast<std::size_t>(which)];
}

// A tinted icon. The asset strokes are white, so one asset serves both themes
// and the tint is what colours it.
//
// An Image node with a tight Frame, the same path the sidebar navigation icons
// take. A Canvas plus DrawImage recorded nothing for a VectorAsset here, which
// left every glyph as an empty box; DrawRect in the same painter did draw, so
// the painter ran and only the vector image was dropped.
export View glyph(Ico which, float size, Color color) {
    // Bare Image, no Frame and no fit: those variants measured it to nothing in
    // the KPI tile headers. The caller's box decides where it sits; `size` is
    // kept for the layout contract only (see the shortcut note above).
    (void)size;
    return Image(ImageVariant{icon(which)}).Tint(color);
}

// ── shared typography ───────────────────────────────────────────────────────

export View Busy(std::string label) {
    return Row {
        ProgressCircle(),
        Text(std::move(label), TextRole::Label),
    }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Center));
}

// 13.5dp body text on the surface colour: the default for a row of data.
export [[huxerui::composable]]
View Body(std::string text, std::optional<Color> color = std::nullopt) {
    const ThemeSpec &theme = UseTheme();
    return Text(std::move(text), TextRole::Body)
        .With(Foreground(color.value_or(theme.colors.on_surface)));
}

// Identifiers, model names, URLs and numbers: monospace so digits line up in a
// column and a slug never reads as prose.
export [[huxerui::composable]]
View Mono(std::string text, float size = 12.5F, std::optional<Color> color = std::nullopt) {
    const ThemeSpec &theme = UseTheme();
    return Text(std::move(text), TextRole::Body)
        .Style(TextStyle{.font = Font::Monospace(size),
                         .foreground = color.value_or(theme.colors.on_surface)});
}

export [[huxerui::composable]]
View Caption(std::string text) {
    const ThemeSpec &theme = UseTheme();
    return Text(std::move(text), TextRole::Label)
        .With(Foreground(theme.colors.on_surface_variant));
}

export [[huxerui::composable]]
View ErrorText(std::string text) {
    // By value. A composable is called later than its call site, so a
    // `string_view` over a temporary (every `std::format` result) is already
    // dangling when the text is built, and the garbage reaches HuxerUI's UTF-8
    // check and unmounts the window.
    const ThemeSpec &theme = UseTheme();
    return Text(std::move(text), TextRole::Label).With(Foreground(theme.colors.error));
}

// ── button emphasis hierarchy ───────────────────────────────────────────────

export [[huxerui::composable]]
View TonalBtn(View button, bool compact = false) {
    const ThemeSpec &theme = UseTheme();
    ButtonStyle style;
    style.normal = {
        .background = theme.colors.secondary_container,
        .corner_radii = CornerRadii{18.0F},
    };
    style.label_style = TextStyle{
        Font::FromFamily(theme.typography.family, compact ? 13.0F : 13.5F)
            .WithWeight(FontWeight::Medium),
        theme.colors.on_secondary_container};
    style.disabled = {
        .background = withAlpha(theme.colors.on_surface, 0.08F),
        .foreground = withAlpha(theme.colors.on_surface, 0.38F),
    };
    style.padding = compact ? EdgeInsets::Symmetric(12.0F, 6.0F)
                            : EdgeInsets::Symmetric(16.0F, 8.0F);
    style.minimum_width = 0.0F;
    style.minimum_height = compact ? 32.0F : 36.0F;
    style.indication = md3Indication(theme.colors.on_secondary_container, theme);
    return ProvideEnvironment(std::move(style), std::move(button));
}

export [[huxerui::composable]]
View OutlinedBtn(View button, bool compact = false) {
    const ThemeSpec &theme = UseTheme();
    ButtonStyle style;
    style.normal = {
        .background = Color::Transparent(),
        .border = Border{outlineSubtle(theme), 1.0F},
        .corner_radii = CornerRadii{18.0F},
    };
    style.label_style = TextStyle{
        Font::FromFamily(theme.typography.family, compact ? 13.0F : 13.5F)
            .WithWeight(FontWeight::Medium),
        theme.colors.on_surface};
    style.disabled = {
        .background = Color::Transparent(),
        .foreground = withAlpha(theme.colors.on_surface, 0.38F),
        .border = Border{withAlpha(theme.colors.on_surface, 0.12F), 1.0F},
    };
    style.padding = compact ? EdgeInsets::Symmetric(12.0F, 6.0F)
                            : EdgeInsets::Symmetric(16.0F, 8.0F);
    style.minimum_width = 0.0F;
    style.minimum_height = compact ? 32.0F : 36.0F;
    style.indication = md3Indication(theme.colors.on_surface, theme);
    return ProvideEnvironment(std::move(style), std::move(button));
}

export [[huxerui::composable]]
View TextBtn(View button, bool muted = false) {
    const ThemeSpec &theme = UseTheme();
    const Color fg = muted ? theme.colors.on_surface_variant : theme.colors.primary;
    ButtonStyle style;
    style.normal = {
        .background = Color::Transparent(),
        .corner_radii = CornerRadii{16.0F},
    };
    style.label_style = TextStyle{
        Font::FromFamily(theme.typography.family, 13.0F).WithWeight(FontWeight::Medium), fg};
    style.disabled = {
        .background = Color::Transparent(),
        .foreground = withAlpha(theme.colors.on_surface, 0.38F),
    };
    style.padding = EdgeInsets::Symmetric(10.0F, 6.0F);
    style.minimum_width = 0.0F;
    style.minimum_height = 32.0F;
    style.indication = md3Indication(fg, theme);
    return ProvideEnvironment(std::move(style), std::move(button));
}

export [[huxerui::composable]]
View CompactIconBtn(View icon_button) {
    const ThemeSpec &theme = UseTheme();
    return ProvideEnvironment(makeIconBtnStyle(theme, 24.0F, 28.0F, 28.0F),
                              std::move(icon_button));
}

export [[huxerui::composable]]
View DangerBtn(View button, bool filled_tonal = false) {
    const ThemeSpec &theme = UseTheme();
    const Tone err = toneOf(theme, ToneRole::Error);
    ButtonStyle style;
    style.normal = {
        .background = filled_tonal ? err.bg : Color::Transparent(),
        .corner_radii = CornerRadii{18.0F},
    };
    style.label_style = TextStyle{
        Font::FromFamily(theme.typography.family, 13.0F).WithWeight(FontWeight::Medium), err.fg};
    style.disabled = {
        .background = Color::Transparent(),
        .foreground = withAlpha(theme.colors.on_surface, 0.38F),
    };
    style.padding = filled_tonal ? EdgeInsets::Symmetric(14.0F, 7.0F)
                                 : EdgeInsets::Symmetric(10.0F, 6.0F);
    style.minimum_width = 0.0F;
    style.minimum_height = filled_tonal ? 36.0F : 32.0F;
    style.indication = md3Indication(err.fg, theme);
    return ProvideEnvironment(std::move(style), std::move(button));
}

// ── form controls ───────────────────────────────────────────────────────────

export [[huxerui::composable]]
View SearchField(State<TextEditingValue> value, std::string placeholder,
                 std::function<void(const TextEditingValue &)> on_changed) {
    const ThemeSpec &theme = UseTheme();
    TextFieldStyle style = TextFieldStyle::Default();
    style.variant = TextFieldVariant::Outlined;
    style.label_placement = TextFieldLabelPlacement::Hidden;
    style.outlined.background = theme.colors.surface_container_low;
    style.outlined.border = outlineSubtle(theme);
    style.outlined.hovered_border = theme.colors.on_surface_variant;
    style.outlined.focused_border = theme.colors.primary;
    style.outlined.corner_radii = CornerRadii{21.0F};
    style.outlined.minimum_height = 40.0F;
    style.text_style = TextStyle{Font::FromFamily(theme.typography.family, 13.5F),
                                 theme.colors.on_surface};
    style.placeholder_style = TextStyle{Font::FromFamily(theme.typography.family, 13.5F),
                                        theme.colors.on_surface_variant};
    style.padding = EdgeInsets::Symmetric(12.0F, 8.0F);
    style.leading_icon = theme.colors.on_surface_variant;
    style.leading_icon_size = 24.0F;
    style.icon_spacing = 6.0F;
    style.caret = theme.colors.primary;
    style.selection = withAlpha(theme.colors.primary, 0.28F);
    return ProvideEnvironment(
        std::move(style),
        TextField(value)
            .LeadingIcon(ImageVariant{icon(Ico::Search)})
            .Placeholder(std::move(placeholder))
            .OnChanged(std::move(on_changed)));
}

export [[huxerui::composable]]
View LabeledSelect(std::string label, View select_control) {
    return Column {
        Caption(std::move(label)),
        std::move(select_control),
    }.With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Stretch));
}

export [[huxerui::composable]]
View SettingToggleRow(std::string label, std::string hint, bool checked, bool enabled,
                      std::function<void(bool)> on_changed) {
    const ThemeSpec &theme = UseTheme();
    std::string label_text = label;
    std::string semantic_label = std::move(label);
    return Row {
        Column {
            Text(std::move(label_text), TextRole::Body)
                .Style(TextStyle{.font = Font::System(13.5F).WithWeight(FontWeight::Medium),
                                 .foreground = theme.colors.on_surface}),
            hint.empty() ? View{} : Caption(std::move(hint)),
        }.With(Grow(), Spacing(2.0F), CrossAlign(CrossAxisAlignment::Stretch)),
        Switch(checked)
            .With(Enabled(enabled), Semantics{.label = std::move(semantic_label)})
            .OnChanged(std::move(on_changed)),
    }.With(Spacing(12.0F), CrossAlign(CrossAxisAlignment::Center),
           Padding(EdgeInsets::Symmetric(14.0F, 11.0F)),
           Background(theme.colors.surface_container),
           CornerRadius(theme.shapes.medium));
}

// ── card surfaces ───────────────────────────────────────────────────────────

// The one card shape: low tonal tier, 16dp radius, and subtle 1px outline.
export [[huxerui::composable]]
View Card(View content) {
    const ThemeSpec &theme = UseTheme();
    View styled = content;
    return std::move(styled).With(Padding(18.0F), Background(theme.colors.surface_container_low),
                                  CornerRadius(theme.shapes.large),
                                  Border{outlineSubtle(theme), 1.0F});
}

// MD3 Dialog surface: elevated container tier, 24dp radius, generous 24dp pad.
export [[huxerui::composable]]
View DialogCard(View content) {
    const ThemeSpec &theme = UseTheme();
    const bool dark = theme.brightness == ThemeBrightness::Dark;
    View styled = content;
    return std::move(styled).With(
        Padding(24.0F),
        Background(dark ? theme.colors.surface_container_high : theme.colors.surface_container_low),
        CornerRadius(theme.shapes.extra_large),
        Shadow{Color::Rgb(0, 0, 0, dark ? 0.42F : 0.14F), {0.0F, 6.0F}, 20.0F, 0.0F},
        Border{outlineSubtle(theme), 1.0F});
}

// A nested block inside a card: the next surface tier up, no border.
export [[huxerui::composable]]
View TonalCard(View content, bool highlight = false) {
    const ThemeSpec &theme = UseTheme();
    View styled = content;
    return std::move(styled).With(Padding(14.0F),
                                  Background(highlight ? theme.colors.primary_container
                                                       : theme.colors.surface_container),
                                  CornerRadius(theme.shapes.medium));
}

// An accent-bordered card: the low surface tier lifted by a primary hairline.
export [[huxerui::composable]]
View AccentCard(View content) {
    const ThemeSpec &theme = UseTheme();
    const bool dark = theme.brightness == ThemeBrightness::Dark;
    View styled = content;
    return std::move(styled).With(
        Padding(18.0F), Background(theme.colors.surface_container_low),
        CornerRadius(theme.shapes.large),
        Border{withAlpha(theme.colors.primary, dark ? 0.42F : 0.30F), 1.0F});
}

// ── data display ────────────────────────────────────────────────────────────

// A status capsule.
export [[huxerui::composable]]
View BadgePill(std::string label, ToneRole role = ToneRole::Info, bool dot = false) {
    const ThemeSpec &theme = UseTheme();
    const Tone tone = toneOf(theme, role);
    Views parts;
    if (dot) {
        parts.Add(Canvas([tone](PaintContext &paint, Size size) {
            paint.DrawCircle({size.width / 2.0F, size.height / 2.0F}, size.width / 2.0F, tone.fg);
        }).With(Frame{.width = 6.0F, .height = 6.0F}));
    }
    parts.Add(Text(std::move(label), TextRole::Label)
                  .Style(TextStyle{.font = Font::System(12.0F).WithWeight(FontWeight::Medium),
                                   .foreground = tone.fg}));
    return Row {
        std::move(parts),
    }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center),
           Padding(EdgeInsets::Symmetric(10.0F, 3.5F)), Background(tone.bg),
           CornerRadius(theme.shapes.full));
}

// A label/value line with the label muted, used inside every detail panel.
export [[huxerui::composable]]
View FactRow(std::string label, std::string value, bool danger = false) {
    const ThemeSpec &theme = UseTheme();
    return Row {
        Text(std::move(label), TextRole::Label)
            .With(Foreground(theme.colors.on_surface_variant), Frame{.width = 128.0F}),
        Mono(std::move(value), 12.5F,
             danger ? theme.colors.error : theme.colors.on_surface)
            .With(Grow()),
    }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Center));
}

export [[huxerui::composable]]
View SectionTitle(std::string title, std::string note = {}) {
    const ThemeSpec &theme = UseTheme();
    return Column {
        Text(std::move(title), TextRole::Title)
            .Style(TextStyle{.font = Font::System(16.0F).WithWeight(FontWeight::SemiBold),
                             .foreground = theme.colors.on_surface}),
        note.empty() ? View{}
                     : Text(std::move(note), TextRole::Label)
                           .Style(TextStyle{.font = Font::System(12.5F),
                                            .foreground = theme.colors.on_surface_variant}),
    }.With(Spacing(2.0F), CrossAlign(CrossAxisAlignment::Stretch));
}

// The page headline: one per page, larger than any card title so the eye lands
// on it before the content.
export [[huxerui::composable]]
View PageHeadline(std::string title, std::string subtitle) {
    const ThemeSpec &theme = UseTheme();
    return Column {
        Text(std::move(title), TextRole::Title)
            .Style(TextStyle{.font = Font::System(22.0F).WithWeight(FontWeight::SemiBold),
                             .foreground = theme.colors.on_surface}),
        subtitle.empty() ? View{}
                         : Text(std::move(subtitle), TextRole::Body)
                               .With(Foreground(theme.colors.on_surface_variant)),
    }.With(Spacing(3.0F), CrossAlign(CrossAxisAlignment::Stretch));
}

// A KPI tile: label, big number, note, and an icon in a tonal circle.
export [[huxerui::composable]]
View StatTile(std::string label, std::string value, std::string note, Ico which,
              bool danger = false, View footer = {}) {
    const ThemeSpec &theme = UseTheme();
    return Column {
        Row {
            Text(std::move(label), TextRole::Label)
                .Style(TextStyle{.font = Font::System(12.5F).WithWeight(FontWeight::Medium),
                                 .foreground = theme.colors.on_surface_variant})
                .With(Grow()),
            Row { glyph(which, 18.0F, theme.colors.on_primary_container) }
                .With(Frame{.width = 34.0F, .height = 34.0F},
                      MainAlign(MainAxisAlignment::Center),
                      CrossAlign(CrossAxisAlignment::Center),
                      Background(theme.colors.primary_container),
                      CornerRadius(theme.shapes.full)),
        }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)),
        Text(std::move(value), TextRole::Title)
            .Style(TextStyle{.font = Font::System(24.0F).WithWeight(FontWeight::SemiBold),
                             .foreground = danger ? theme.colors.error : theme.colors.on_surface}),
        Text(std::move(note), TextRole::Label)
            .Style(TextStyle{.font = Font::System(12.0F),
                             .foreground = theme.colors.on_surface_variant}),
        std::move(footer),
    }.With(Spacing(5.0F), CrossAlign(CrossAxisAlignment::Stretch), Padding(16.0F),
           Background(theme.colors.surface_container_low), CornerRadius(theme.shapes.large),
           Border{outlineSubtle(theme), 1.0F});
}

// A compact summary tile for the page toolbars. One line — number then label —
// tinted by its semantic role.
export [[huxerui::composable]]
View SummaryTile(std::string label, std::string value, ToneRole role = ToneRole::Neutral) {
    const ThemeSpec &theme = UseTheme();
    const Tone tone = toneOf(theme, role);
    const Color bg = role == ToneRole::Neutral ? theme.colors.surface_container_low : tone.bg;
    const Color fg = role == ToneRole::Neutral ? theme.colors.on_surface : tone.fg;
    return Row {
        Text(std::move(value), TextRole::Title)
            .Style(TextStyle{.font = Font::System(17.0F).WithWeight(FontWeight::SemiBold),
                             .foreground = fg}),
        Text(std::move(label), TextRole::Label)
            .With(Foreground(role == ToneRole::Neutral ? theme.colors.on_surface_variant : tone.fg)),
    }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center), Padding(EdgeInsets{
               .top = 6.0F, .right = 12.0F, .bottom = 6.0F, .left = 12.0F}),
           Background(bg), CornerRadius(theme.shapes.medium),
           Border{role == ToneRole::Neutral ? outlineSubtle(theme) : withAlpha(tone.fg, 0.22F), 1.0F});
}

// Nothing to show, and what to do about it.
export [[huxerui::composable]]
View EmptyState(Ico which, std::string title, std::string description, View action = {}) {
    const ThemeSpec &theme = UseTheme();
    return Column {
        Row {
            Row { glyph(which, 22.0F, theme.colors.on_primary_container) }
                .With(Frame{.width = 48.0F, .height = 48.0F},
                      MainAlign(MainAxisAlignment::Center),
                      CrossAlign(CrossAxisAlignment::Center)),
        }.With(Background(theme.colors.primary_container), CornerRadius(theme.shapes.large)),
        Text(std::move(title), TextRole::Title)
            .Style(TextStyle{.font = Font::System(16.0F).WithWeight(FontWeight::SemiBold),
                             .foreground = theme.colors.on_surface}),
        Text(std::move(description), TextRole::Body)
            .With(Foreground(theme.colors.on_surface_variant)),
        action,
    }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center), Padding(24.0F));
}
