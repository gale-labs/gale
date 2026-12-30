export module gale.desktop.kit;

import std;
import huxerui;
import huxerui.icons;
import huxerui.skeleton;

using namespace huxerui;
namespace icons = huxerui::icons;
namespace skel = huxerui::skeleton;

// ── design system ───────────────────────────────────────────────────────────
//
// Calm Linear/Swiss desktop aesthetic:
// - Restrained cool-neutral surface ladder, 1px subtle borders ONLY where grouping is required
// - 4 strict font sizes (Display 20, Title 15, Body 13, Small 12)
// - Color reserved strictly for primary action, selection, warning, and error
// - Lucide vector stroke icons and structure-matching Pulse skeletons

export inline constexpr float kFontDisplay = 20.0F;
export inline constexpr float kFontTitle = 15.0F;
export inline constexpr float kFontBody = 13.0F;
export inline constexpr float kFontSmall = 12.0F;
export inline constexpr float kPageMaxWidth = 1040.0F;

export Color withAlpha(Color color, float alpha) {
    color.alpha = alpha;
    return color;
}

export Color outlineSubtle(const ThemeSpec &theme) {
    return withAlpha(theme.colors.outline, theme.brightness == ThemeBrightness::Dark ? 0.65F : 0.72F);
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
        theme.colors.secondary_container = Color::Rgb(37, 43, 59);
        theme.colors.on_secondary_container = Color::Rgb(226, 232, 240);
        theme.colors.tertiary_container = Color::Rgb(37, 43, 59);
        theme.colors.on_tertiary_container = Color::Rgb(226, 232, 240);
        theme.colors.background = Color::Rgb(15, 17, 23);
        theme.colors.surface = Color::Rgb(15, 17, 23);
        theme.colors.surface_container_low = Color::Rgb(22, 25, 34);
        theme.colors.surface_container = Color::Rgb(29, 33, 45);
        theme.colors.surface_container_high = Color::Rgb(37, 42, 56);
        theme.colors.surface_container_highest = Color::Rgb(48, 55, 74);
        theme.colors.on_surface = Color::Rgb(241, 245, 249);
        theme.colors.on_surface_variant = Color::Rgb(148, 163, 184);
        theme.colors.outline = Color::Rgb(50, 58, 76);
        theme.colors.inverse_surface = Color::Rgb(226, 232, 240);
        theme.colors.inverse_on_surface = Color::Rgb(15, 23, 42);
        theme.colors.error = Color::Rgb(248, 113, 113);
        theme.colors.scrim = Color::Rgb(0, 0, 0, 0.56F);
    } else {
        theme.colors.primary = Color::Rgb(37, 99, 235);
        theme.colors.on_primary = Color::White();
        theme.colors.primary_container = Color::Rgb(219, 234, 254);
        theme.colors.on_primary_container = Color::Rgb(30, 64, 175);
        theme.colors.secondary = Color::Rgb(71, 85, 105);
        theme.colors.on_secondary = Color::White();
        theme.colors.secondary_container = Color::Rgb(236, 240, 246);
        theme.colors.on_secondary_container = Color::Rgb(30, 41, 59);
        theme.colors.tertiary_container = Color::Rgb(236, 240, 246);
        theme.colors.on_tertiary_container = Color::Rgb(30, 41, 59);
        theme.colors.background = Color::Rgb(247, 248, 250);
        theme.colors.surface = Color::Rgb(247, 248, 250);
        theme.colors.surface_container_low = Color::White();
        theme.colors.surface_container = Color::Rgb(240, 243, 247);
        theme.colors.surface_container_high = Color::Rgb(231, 235, 241);
        theme.colors.surface_container_highest = Color::Rgb(220, 226, 236);
        theme.colors.on_surface = Color::Rgb(17, 24, 39);
        theme.colors.on_surface_variant = Color::Rgb(100, 110, 128);
        theme.colors.outline = Color::Rgb(218, 223, 232);
        theme.colors.inverse_surface = Color::Rgb(30, 41, 59);
        theme.colors.inverse_on_surface = Color::Rgb(248, 250, 252);
        theme.colors.error = Color::Rgb(220, 38, 38);
        theme.colors.scrim = Color::Rgb(15, 23, 42, 0.34F);
    }
    theme.shapes = {.extra_small = 4.0F, .small = 6.0F, .medium = 8.0F, .large = 10.0F,
                    .extra_large = 12.0F, .full = 10000.0F};
    theme.typography = {.body_large = kFontTitle, .body_medium = kFontBody, .body_small = kFontSmall,
                        .label_large = kFontBody, .title_large = kFontDisplay,
                        .headline_small = kFontDisplay, .family = FontFamily::System()};
    theme.spacing = {.extra_small = 4.0F, .small = 8.0F, .medium = 12.0F, .large = 16.0F,
                     .extra_large = 24.0F};
    theme.elevation = {.low = 1.0F, .medium = 2.0F, .high = 4.0F};
    return theme;
}

export Indication md3Indication(Color color, const ThemeSpec &theme) {
    Color hover = color;
    hover.alpha *= 0.06F;
    Color press = color;
    press.alpha *= 0.11F;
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
    style.normal.corner_radii = CornerRadii{theme.shapes.medium};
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
    disabled_bg.alpha *= 0.08F;
    Color disabled_fg = theme.colors.on_surface;
    disabled_fg.alpha *= 0.38F;

    ButtonStyle primary_btn;
    primary_btn.normal = {
        .background = theme.colors.primary,
        .corner_radii = CornerRadii{8.0F},
    };
    primary_btn.disabled = {
        .background = disabled_bg,
        .foreground = disabled_fg,
    };
    primary_btn.label_style = TextStyle{
        Font::FromFamily(theme.typography.family, kFontBody).WithWeight(FontWeight::Medium),
        theme.colors.on_primary};
    primary_btn.padding = EdgeInsets::Symmetric(14.0F, 7.0F);
    primary_btn.minimum_width = 0.0F;
    primary_btn.minimum_height = 34.0F;
    primary_btn.indication = md3Indication(theme.colors.on_primary, theme);
    def.Set(primary_btn);

    def.Set(makeIconBtnStyle(theme, 18.0F, 34.0F, 32.0F));

    TextFieldStyle tf = TextFieldStyle::Default();
    tf.variant = TextFieldVariant::Outlined;
    tf.outlined.background = theme.colors.surface_container_low;
    tf.outlined.disabled_background = withAlpha(theme.colors.on_surface, 0.04F);
    tf.outlined.border = soft_outline;
    tf.outlined.hovered_border = theme.colors.on_surface_variant;
    tf.outlined.focused_border = theme.colors.primary;
    tf.outlined.disabled_border = withAlpha(theme.colors.on_surface, 0.12F);
    tf.outlined.corner_radii = CornerRadii{8.0F};
    tf.outlined.minimum_height = 36.0F;
    tf.filled.background = theme.colors.surface_container;
    tf.filled.border = soft_outline;
    tf.filled.hovered_border = theme.colors.on_surface_variant;
    tf.filled.focused_border = theme.colors.primary;
    tf.filled.corner_radii = CornerRadii::Top(8.0F);
    tf.filled.minimum_height = 36.0F;
    tf.text_style = TextStyle{Font::FromFamily(theme.typography.family, kFontBody),
                              theme.colors.on_surface};
    tf.label_style = TextStyle{Font::FromFamily(theme.typography.family, kFontSmall),
                               theme.colors.on_surface_variant};
    tf.floating_label_style = TextStyle{Font::FromFamily(theme.typography.family, kFontSmall),
                                        theme.colors.on_surface_variant};
    tf.placeholder_style = TextStyle{Font::FromFamily(theme.typography.family, kFontBody),
                                     withAlpha(theme.colors.on_surface_variant, 0.72F)};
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
    tf.padding = EdgeInsets::Symmetric(10.0F, 7.0F);
    tf.leading_icon_size = 18.0F;
    tf.trailing_icon_size = 18.0F;
    tf.focused_label = theme.colors.primary;
    tf.caret = theme.colors.primary;
    tf.error_caret = theme.colors.error;
    tf.composition = theme.colors.primary;
    tf.validation_error = theme.colors.error;
    tf.validation_text_style =
        TextStyle{Font::FromFamily(theme.typography.family, kFontSmall), theme.colors.error};
    tf.selection = withAlpha(theme.colors.primary, 0.24F);
    def.Set(tf);

    SelectStyle sel = SelectStyle::Default();
    sel.background = theme.colors.surface_container_low;
    sel.foreground = theme.colors.on_surface;
    sel.border = Border{soft_outline, 1.0F};
    sel.indicator = theme.colors.on_surface_variant;
    sel.popup_surface = {
        .background = dark ? theme.colors.surface_container_high : theme.colors.surface_container_low,
        .border = Border{soft_outline, 1.0F},
        .corner_radii = CornerRadii{10.0F},
        .shadow = Shadow{Color::Rgb(0, 0, 0, dark ? 0.36F : 0.12F), {0.0F, 4.0F}, 12.0F, 0.0F},
    };
    sel.active_item_background = withAlpha(theme.colors.on_surface, 0.05F);
    sel.selected_item_background = withAlpha(theme.colors.primary, 0.12F);
    sel.validation_error = theme.colors.error;
    sel.validation_text_style =
        TextStyle{Font::FromFamily(theme.typography.family, kFontSmall), theme.colors.error};
    sel.corner_radii = CornerRadii{8.0F};
    sel.minimum_height = 36.0F;
    sel.minimum_item_height = 34.0F;
    sel.trigger_padding = EdgeInsets::Symmetric(10.0F, 7.0F);
    sel.item_padding = EdgeInsets::Symmetric(10.0F, 7.0F);
    sel.indication = md3Indication(theme.colors.on_surface, theme);
    sel.item_indication = md3Indication(theme.colors.on_surface, theme);
    def.Set(sel);

    ProgressBarStyle pb = ProgressBarStyle::Default();
    pb.height = 4.0F;
    pb.corner_radius = 2.0F;
    pb.track_color = theme.colors.surface_container_highest;
    pb.indicator = theme.colors.primary;
    pb.track_gap = 0.0F;
    pb.stop_indicator_size = 0.0F;
    def.Set(pb);

    TabsStyle tabs = TabsStyle::Default();
    tabs.background = Color::Transparent();
    tabs.label_style = TextStyle{
        Font::FromFamily(theme.typography.family, kFontBody).WithWeight(FontWeight::Medium),
        theme.colors.on_surface_variant};
    tabs.selected_label = theme.colors.on_surface;
    tabs.disabled_label = disabled_fg;
    tabs.indicator = theme.colors.primary;
    tabs.indicator_sizing = TabIndicatorSizing::Content;
    tabs.indicator_min_width = 24.0F;
    tabs.indicator_height = 2.0F;
    tabs.indicator_corner_radius = 1.0F;
    tabs.divider_color = soft_outline;
    tabs.divider_height = 1.0F;
    tabs.minimum_height = 38.0F;
    tabs.expand_items = false;
    tabs.indicator_motion = TweenSpec{.duration = 0.08};
    tabs.indication = md3Indication(theme.colors.on_surface, theme);
    def.Set(tabs);

    SegmentedButtonStyle seg = SegmentedButtonStyle::Default();
    seg.background = Color::Transparent();
    seg.selected_background = theme.colors.surface_container_high;
    seg.label_style = TextStyle{Font::FromFamily(theme.typography.family, kFontBody),
                                theme.colors.on_surface_variant};
    seg.selected_label = theme.colors.on_surface;
    seg.border = Border{soft_outline, 1.0F};
    seg.selected_border = Border{soft_outline, 1.0F};
    seg.padding = EdgeInsets::Symmetric(12.0F, 6.0F);
    seg.minimum_height = 34.0F;
    seg.corner_radii = CornerRadii{8.0F};
    seg.indication = md3Indication(theme.colors.on_surface, theme);
    seg.selected_indication = md3Indication(theme.colors.on_surface, theme);
    def.Set(seg);

    ChipStyle chip = ChipStyle::Default();
    chip.normal = {
        .background = Color::Transparent(),
        .border = Border{soft_outline, 1.0F},
        .corner_radii = CornerRadii{8.0F},
    };
    chip.selected = {
        .background = theme.colors.surface_container_high,
        .foreground = theme.colors.on_surface,
        .border = Border{theme.colors.on_surface_variant, 1.0F},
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
    chip.label_style = TextStyle{Font::FromFamily(theme.typography.family, kFontSmall),
                                 theme.colors.on_surface_variant};
    chip.padding = EdgeInsets::Symmetric(10.0F, 5.0F);
    chip.minimum_height = 28.0F;
    chip.indication = md3Indication(theme.colors.on_surface, theme);
    chip.selected_indication = md3Indication(theme.colors.on_surface, theme);
    def.Set(chip);

    NavigationPaneStyle nav = NavigationPaneStyle::Default();
    nav.surface = {.background = theme.colors.surface_container_low};
    nav.label_style = TextStyle{
        Font::FromFamily(theme.typography.family, kFontBody).WithWeight(FontWeight::Medium),
        theme.colors.on_surface_variant};
    nav.selected_content = theme.colors.on_surface;
    nav.disabled_content = disabled_fg;
    nav.indicator = withAlpha(theme.colors.on_surface, dark ? 0.08F : 0.06F);
    nav.item_margin = EdgeInsets::Symmetric(0.0F, 1.5F);
    nav.item_padding = EdgeInsets::Symmetric(10.0F, 0.0F);
    nav.expanded_min_width = 196.0F;
    nav.item_height = 36.0F;
    nav.icon_size = 18.0F;
    nav.icon_spacing = 10.0F;
    nav.indicator_corner_radius = theme.shapes.medium;
    nav.indication = md3Indication(theme.colors.on_surface, theme);
    def.Set(nav);

    DividerStyle div = DividerStyle::Default();
    div.color = soft_outline;
    div.thickness = 1.0F;
    def.Set(div);

    SwitchStyle sw = SwitchStyle::Default();
    sw.unchecked_track = withAlpha(theme.colors.on_surface_variant, dark ? 0.34F : 0.25F);
    sw.checked_track = theme.colors.primary;
    sw.unchecked_thumb = dark ? Color::Rgb(226, 232, 240) : Color::White();
    sw.checked_thumb = theme.colors.on_primary;
    sw.disabled_unchecked_track = withAlpha(theme.colors.on_surface, 0.12F);
    sw.disabled_checked_track = withAlpha(theme.colors.on_surface, 0.16F);
    sw.disabled_unchecked_thumb = disabled_fg;
    sw.disabled_checked_thumb = disabled_fg;
    def.Set(sw);

    ScrollBarStyle sb = ScrollBarStyle::Default();
    sb.thickness = 5.0F;
    sb.minimum_thumb_extent = 28.0F;
    sb.margin = 3.0F;
    sb.corner_radius = 2.5F;
    sb.fade_in_duration = 0.10F;
    sb.fade_out_delay = 0.80F;
    sb.fade_out_duration = 0.25F;
    sb.track_color = Color::Transparent();
    sb.thumb_color = withAlpha(theme.colors.on_surface_variant, dark ? 0.36F : 0.28F);
    def.Set(sb);

    skel::SkeletonStyle sk;
    sk.animation = skel::SkeletonAnimation::Pulse;
    sk.base_color = theme.colors.surface_container;
    sk.highlight_color = theme.colors.surface_container_high;
    sk.corner_radius = 6.0F;
    sk.animation_duration = std::chrono::milliseconds{1500};
    def.Set(sk);

    return def;
}

// ── semantic status tones ───────────────────────────────────────────────────
// Color carries meaning exclusively for active error, warning, info, or explicit OK states.

export struct Tone {
    Color fg;
    Color bg;
};

export enum class ToneRole { Ok, Warn, Error, Info, Neutral };

export Tone toneOf(const ThemeSpec &theme, ToneRole role) {
    const bool dark = theme.brightness == ThemeBrightness::Dark;
    switch (role) {
        case ToneRole::Ok:
            return dark ? Tone{Color::Rgb(110, 231, 183), withAlpha(Color::Rgb(16, 185, 129), 0.14F)}
                        : Tone{Color::Rgb(21, 128, 61), withAlpha(Color::Rgb(22, 163, 74), 0.10F)};
        case ToneRole::Warn:
            return dark ? Tone{Color::Rgb(252, 211, 77), withAlpha(Color::Rgb(245, 158, 11), 0.15F)}
                        : Tone{Color::Rgb(180, 83, 9), withAlpha(Color::Rgb(217, 119, 6), 0.10F)};
        case ToneRole::Error:
            return dark ? Tone{Color::Rgb(252, 165, 165), withAlpha(Color::Rgb(239, 68, 68), 0.16F)}
                        : Tone{Color::Rgb(185, 28, 28), withAlpha(Color::Rgb(220, 38, 38), 0.10F)};
        case ToneRole::Info:
            return dark ? Tone{Color::Rgb(147, 197, 253), withAlpha(Color::Rgb(59, 130, 246), 0.16F)}
                        : Tone{Color::Rgb(29, 78, 216), withAlpha(Color::Rgb(37, 99, 235), 0.10F)};
        case ToneRole::Neutral:
        default:
            return dark ? Tone{theme.colors.on_surface_variant, theme.colors.surface_container}
                        : Tone{theme.colors.on_surface_variant, theme.colors.surface_container};
    }
}

// ── icons (HuxerUI Lucide + Gale brand mark) ────────────────────────────────

export enum class Ico {
    Logo, Overview, Providers, Routes, Logs, Plugins, Settings, Refresh, Copy, Check, Plus, Minus,
    Edit, Trash, Probe, Search, Pause, Play, Download, Upload, Key, Eye, EyeOff, Sun, Moon, Globe,
    Power, Sliders, ExternalLink, ChevronDown, ChevronUp, ChevronRight, ChevronLeft, ArrowUp,
    ArrowDown, ArrowRight, Alert, Info, Database, Activity, Shield, X, Terminal, Layers, Clock,
    Count,
};

namespace {
const icons::IconData &lucideOf(Ico which) {
    switch (which) {
        case Ico::Overview: return icons::layout_dashboard;
        case Ico::Providers: return icons::server;
        case Ico::Routes: return icons::route;
        case Ico::Logs: return icons::scroll_text;
        case Ico::Plugins: return icons::plug;
        case Ico::Settings: return icons::settings;
        case Ico::Refresh: return icons::refresh_cw;
        case Ico::Copy: return icons::copy;
        case Ico::Check: return icons::check;
        case Ico::Plus: return icons::plus;
        case Ico::Minus: return icons::minus;
        case Ico::Edit: return icons::pencil;
        case Ico::Trash: return icons::trash;
        case Ico::Probe: return icons::activity;
        case Ico::Search: return icons::search;
        case Ico::Pause: return icons::pause;
        case Ico::Play: return icons::play;
        case Ico::Download: return icons::download;
        case Ico::Upload: return icons::upload;
        case Ico::Key: return icons::key;
        case Ico::Eye: return icons::eye;
        case Ico::EyeOff: return icons::eye_off;
        case Ico::Sun: return icons::sun;
        case Ico::Moon: return icons::moon;
        case Ico::Globe: return icons::globe;
        case Ico::Power: return icons::power;
        case Ico::Sliders: return icons::sliders_horizontal;
        case Ico::ExternalLink: return icons::external_link;
        case Ico::ChevronDown: return icons::chevron_down;
        case Ico::ChevronUp: return icons::chevron_up;
        case Ico::ChevronRight: return icons::chevron_right;
        case Ico::ChevronLeft: return icons::chevron_left;
        case Ico::ArrowUp: return icons::arrow_up;
        case Ico::ArrowDown: return icons::arrow_down;
        case Ico::ArrowRight: return icons::arrow_right;
        case Ico::Alert: return icons::triangle_exclamation_point;
        case Ico::Info: return icons::info;
        case Ico::Database: return icons::database;
        case Ico::Activity: return icons::activity;
        case Ico::Shield: return icons::shield;
        case Ico::X: return icons::x;
        case Ico::Terminal: return icons::terminal;
        case Ico::Layers: return icons::layers;
        case Ico::Clock: return icons::clock;
        case Ico::Logo:
        case Ico::Count:
        default:
            return icons::activity;
    }
}
constexpr float kFpInvScale = 1.0F / 256.0F;
constexpr float kRotInvScaleRad = (1.0F / 64.0F) * (std::numbers::pi_v<float> / 180.0F);

enum Opcode : std::uint8_t {
    kOpMoveTo = 0x01,
    kOpLineTo = 0x02,
    kOpHLineTo = 0x03,
    kOpVLineTo = 0x04,
    kOpQuadTo = 0x05,
    kOpCubicTo = 0x06,
    kOpArcTo = 0x07,
    kOpClose = 0x08,
    kOpLine = 0x09,
    kOpRect = 0x0A,
    kOpRoundRect = 0x0B,
    kOpEllipticalRoundRect = 0x0C,
    kOpCircle = 0x0D,
    kOpFilledCircle = 0x0E,
    kOpEllipse = 0x0F,
};

void appendEllipseScaled(Path &path, float cx, float cy, float rx, float ry) {
    if (rx <= 0.0F || ry <= 0.0F) {
        return;
    }
    path.MoveTo({cx + rx, cy})
        .ArcTo({rx, ry}, 0.0F, ArcSize::Small, ArcDirection::Clockwise, {cx - rx, cy})
        .ArcTo({rx, ry}, 0.0F, ArcSize::Small, ArcDirection::Clockwise, {cx + rx, cy})
        .Close();
}

void appendRoundedRectScaled(Path &path, float x, float y, float w, float h, float rx, float ry) {
    if (w <= 0.0F || h <= 0.0F) {
        return;
    }
    rx = std::clamp(rx, 0.0F, w * 0.5F);
    ry = std::clamp(ry, 0.0F, h * 0.5F);
    if (rx <= 0.0F || ry <= 0.0F) {
        path.MoveTo({x, y}).LineTo({x + w, y}).LineTo({x + w, y + h}).LineTo({x, y + h}).Close();
        return;
    }
    path.MoveTo({x + rx, y});
    if (w > 2.0F * rx) {
        path.LineTo({x + w - rx, y});
    }
    path.ArcTo({rx, ry}, 0.0F, ArcSize::Small, ArcDirection::Clockwise, {x + w, y + ry});
    if (h > 2.0F * ry) {
        path.LineTo({x + w, y + h - ry});
    }
    path.ArcTo({rx, ry}, 0.0F, ArcSize::Small, ArcDirection::Clockwise, {x + w - rx, y + h});
    if (w > 2.0F * rx) {
        path.LineTo({x + rx, y + h});
    }
    path.ArcTo({rx, ry}, 0.0F, ArcSize::Small, ArcDirection::Clockwise, {x, y + h - ry});
    if (h > 2.0F * ry) {
        path.LineTo({x, y + ry});
    }
    path.ArcTo({rx, ry}, 0.0F, ArcSize::Small, ArcDirection::Clockwise, {x + rx, y});
    path.Close();
}

// GTK 4.16's gtk_snapshot_append_cairo miscomputes Cairo clip bounds whenever a VectorAsset
// triggers gtk_snapshot_scale (view_box != destination). Decoding Lucide bytecode pre-scaled to
// match the exact layout box guarantees view_box == intrinsic_size == destination (scale = 1.0).
VectorAsset decodeScaledLucide(const icons::IconData &icon_data, float target_size) {
    const float vb = icon_data.view_box_size > 0 ? static_cast<float>(icon_data.view_box_size) : 24.0F;
    const float s = target_size / vb;
    const float stroke_width = std::clamp(1.6F * (target_size / 20.0F), 1.25F, 1.85F);
    return VectorAsset::Create({target_size, target_size}, [&](VectorBuilder &builder) {
        Path stroke_path;
        Path fill_path;
        const std::uint8_t *ptr = icon_data.bytecode;
        const std::uint8_t *end = ptr ? ptr + icon_data.bytecode_size : nullptr;
        const auto has = [&](std::size_t n) { return ptr != nullptr && static_cast<std::size_t>(end - ptr) >= n; };
        const auto read_u8 = [&]() -> std::uint8_t { return has(1) ? *ptr++ : 0U; };
        const auto read_i16 = [&]() -> std::int16_t {
            if (!has(2)) {
                ptr = end;
                return 0;
            }
            const std::uint16_t lo = ptr[0];
            const std::uint16_t hi = ptr[1];
            ptr += 2;
            return static_cast<std::int16_t>(lo | static_cast<std::uint16_t>(hi << 8U));
        };
        const auto read_coord = [&]() -> float {
            return static_cast<float>(read_i16()) * kFpInvScale * s;
        };

        float cx = 0.0F, cy = 0.0F, sx = 0.0F, sy = 0.0F;
        bool contour_open = false;
        const auto ensure_contour = [&]() {
            if (!contour_open) {
                stroke_path.MoveTo({cx, cy});
                sx = cx;
                sy = cy;
                contour_open = true;
            }
        };

        while (has(1)) {
            const std::uint8_t op = read_u8();
            switch (op) {
                case kOpMoveTo: {
                    const float x = read_coord();
                    const float y = read_coord();
                    stroke_path.MoveTo({x, y});
                    cx = sx = x;
                    cy = sy = y;
                    contour_open = true;
                    break;
                }
                case kOpLineTo: {
                    const float x = read_coord();
                    const float y = read_coord();
                    ensure_contour();
                    stroke_path.LineTo({x, y});
                    cx = x;
                    cy = y;
                    break;
                }
                case kOpHLineTo: {
                    const float x = read_coord();
                    ensure_contour();
                    stroke_path.LineTo({x, cy});
                    cx = x;
                    break;
                }
                case kOpVLineTo: {
                    const float y = read_coord();
                    ensure_contour();
                    stroke_path.LineTo({cx, y});
                    cy = y;
                    break;
                }
                case kOpQuadTo: {
                    const float qx = read_coord();
                    const float qy = read_coord();
                    const float x = read_coord();
                    const float y = read_coord();
                    ensure_contour();
                    stroke_path.QuadraticTo({qx, qy}, {x, y});
                    cx = x;
                    cy = y;
                    break;
                }
                case kOpCubicTo: {
                    const float c1x = read_coord();
                    const float c1y = read_coord();
                    const float c2x = read_coord();
                    const float c2y = read_coord();
                    const float x = read_coord();
                    const float y = read_coord();
                    ensure_contour();
                    stroke_path.CubicTo({c1x, c1y}, {c2x, c2y}, {x, y});
                    cx = x;
                    cy = y;
                    break;
                }
                case kOpArcTo: {
                    const float rx = read_coord();
                    const float ry = read_coord();
                    const float rot_rad = static_cast<float>(read_i16()) * kRotInvScaleRad;
                    const std::uint8_t flags = read_u8();
                    const float x = read_coord();
                    const float y = read_coord();
                    ensure_contour();
                    stroke_path.ArcTo({rx, ry}, rot_rad,
                                      (flags & 1U) != 0U ? ArcSize::Large : ArcSize::Small,
                                      (flags & 2U) != 0U ? ArcDirection::Clockwise : ArcDirection::CounterClockwise,
                                      {x, y});
                    cx = x;
                    cy = y;
                    break;
                }
                case kOpClose:
                    if (contour_open) {
                        stroke_path.Close();
                        contour_open = false;
                    }
                    cx = sx;
                    cy = sy;
                    break;
                case kOpLine: {
                    const float x1 = read_coord(), y1 = read_coord();
                    const float x2 = read_coord(), y2 = read_coord();
                    stroke_path.MoveTo({x1, y1}).LineTo({x2, y2});
                    sx = x1;
                    sy = y1;
                    cx = x2;
                    cy = y2;
                    contour_open = true;
                    break;
                }
                case kOpRect: {
                    const float x = read_coord(), y = read_coord();
                    const float w = read_coord(), h = read_coord();
                    appendRoundedRectScaled(stroke_path, x, y, w, h, 0.0F, 0.0F);
                    cx = sx = x;
                    cy = sy = y;
                    contour_open = false;
                    break;
                }
                case kOpRoundRect: {
                    const float x = read_coord(), y = read_coord();
                    const float w = read_coord(), h = read_coord();
                    const float r = read_coord();
                    appendRoundedRectScaled(stroke_path, x, y, w, h, r, r);
                    cx = sx = x;
                    cy = sy = y;
                    contour_open = false;
                    break;
                }
                case kOpEllipticalRoundRect: {
                    const float x = read_coord(), y = read_coord();
                    const float w = read_coord(), h = read_coord();
                    const float rx = read_coord(), ry = read_coord();
                    appendRoundedRectScaled(stroke_path, x, y, w, h, rx, ry);
                    cx = sx = x;
                    cy = sy = y;
                    contour_open = false;
                    break;
                }
                case kOpCircle: {
                    const float px = read_coord(), py = read_coord(), r = read_coord();
                    appendEllipseScaled(stroke_path, px, py, r, r);
                    cx = sx = px + r;
                    cy = sy = py;
                    contour_open = false;
                    break;
                }
                case kOpFilledCircle: {
                    const float px = read_coord(), py = read_coord(), r = read_coord();
                    appendEllipseScaled(fill_path, px, py, r, r);
                    appendEllipseScaled(stroke_path, px, py, r, r);
                    cx = sx = px + r;
                    cy = sy = py;
                    contour_open = false;
                    break;
                }
                case kOpEllipse: {
                    const float px = read_coord(), py = read_coord();
                    const float rx = read_coord(), ry = read_coord();
                    appendEllipseScaled(stroke_path, px, py, rx, ry);
                    cx = sx = px + rx;
                    cy = sy = py;
                    contour_open = false;
                    break;
                }
                default:
                    ptr = end;
                    break;
            }
        }
        if (!fill_path.IsEmpty()) {
            builder.FillPath(std::move(fill_path), Color::White());
        }
        if (!stroke_path.IsEmpty()) {
            builder.StrokePath(std::move(stroke_path), Color::White(),
                               StrokeStyle{.width = stroke_width,
                                           .cap = StrokeCap::Round,
                                           .join = StrokeJoin::Round});
        }
    });
}

VectorAsset buildScaledLogo(float target_size) {
    const float s = target_size / 24.0F;
    const float stroke_width = std::clamp(1.85F * s, 1.35F, 2.0F);
    return VectorAsset::Create({target_size, target_size}, [&](VectorBuilder &builder) {
        Path p;
        p.MoveTo({3.0F * s, 11.0F * s})
            .LineTo({8.0F * s, 11.0F * s})
            .QuadraticTo({11.0F * s, 11.0F * s}, {15.0F * s, 7.0F * s})
            .LineTo({20.0F * s, 9.0F * s});
        p.MoveTo({3.0F * s, 14.0F * s})
            .LineTo({8.0F * s, 14.0F * s})
            .QuadraticTo({11.0F * s, 14.0F * s}, {15.0F * s, 17.0F * s})
            .LineTo({20.0F * s, 12.0F * s})
            .LineTo({15.0F * s, 12.0F * s});
        builder.StrokePath(std::move(p), Color::White(),
                           StrokeStyle{.width = stroke_width,
                                       .cap = StrokeCap::Round,
                                       .join = StrokeJoin::Round});
    });
}
} // namespace

export const VectorAsset &icon(Ico which, float size = 18.0F) {
    struct Cache {
        std::mutex mu;
        std::deque<VectorAsset> assets;
        std::unordered_map<std::uint64_t, const VectorAsset *> index;
    };
    static Cache cache;
    const float clamped = std::clamp(size, 8.0F, 64.0F);
    const std::uint64_t key =
        (static_cast<std::uint64_t>(which) << 16U) |
        static_cast<std::uint64_t>(std::lround(clamped * 16.0F));
    std::lock_guard lock(cache.mu);
    if (const auto it = cache.index.find(key); it != cache.index.end()) {
        return *it->second;
    }
    cache.assets.push_back(which == Ico::Logo
                               ? buildScaledLogo(clamped)
                               : decodeScaledLucide(lucideOf(which), clamped));
    const VectorAsset *ptr = &cache.assets.back();
    cache.index.emplace(key, ptr);
    return *ptr;
}

export [[huxerui::composable]]
View glyph(Ico which, float size, Color color) {
    return Image(ImageVariant{icon(which, size)})
        .Fit(ImageFit::Contain)
        .Tint(color)
        .With(Frame{.width = size, .height = size});
}

// ── shared typography (strict 4-size scale) ─────────────────────────────────

export View Busy(std::string label) {
    return Row {
        ProgressCircle().With(Frame{.width = 16.0F, .height = 16.0F}),
        Text(std::move(label), TextRole::Label)
            .Style(TextStyle{.font = Font::System(kFontSmall)}),
    }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center));
}

namespace {
Text makeStyledText(std::string text, TextRole role, Font font, Color color, bool single_line) {
    Text node = Text(std::move(text), role).Style(TextStyle{.font = font, .foreground = color});
    if (single_line) {
        return std::move(node).LineLimit(1).Overflow(TextOverflow::Ellipsis);
    }
    return node;
}
} // namespace

export [[huxerui::composable]]
View DisplayText(std::string text, std::optional<Color> color = std::nullopt) {
    const ThemeSpec &theme = UseTheme();
    return makeStyledText(std::move(text), TextRole::Title,
                          Font::System(kFontDisplay).WithWeight(FontWeight::SemiBold),
                          color.value_or(theme.colors.on_surface), false);
}

export [[huxerui::composable]]
View Body(std::string text, std::optional<Color> color = std::nullopt) {
    const ThemeSpec &theme = UseTheme();
    return makeStyledText(std::move(text), TextRole::Body, Font::System(kFontBody),
                          color.value_or(theme.colors.on_surface), false);
}

export [[huxerui::composable]]
View BodyStrong(std::string text, std::optional<Color> color = std::nullopt) {
    const ThemeSpec &theme = UseTheme();
    return makeStyledText(std::move(text), TextRole::Body,
                          Font::System(kFontBody).WithWeight(FontWeight::Medium),
                          color.value_or(theme.colors.on_surface), false);
}

export [[huxerui::composable]]
View BodyStrongLine(std::string text, std::optional<Color> color = std::nullopt) {
    const ThemeSpec &theme = UseTheme();
    return makeStyledText(std::move(text), TextRole::Body,
                          Font::System(kFontBody).WithWeight(FontWeight::Medium),
                          color.value_or(theme.colors.on_surface), true);
}

// Identifiers, URLs, numeric columns: uniform 12dp small or 13dp body monospace.
export [[huxerui::composable]]
View Mono(std::string text, float size = kFontSmall, std::optional<Color> color = std::nullopt) {
    const ThemeSpec &theme = UseTheme();
    const float snapped = size >= kFontBody ? kFontBody : kFontSmall;
    return makeStyledText(std::move(text), TextRole::Body, Font::Monospace(snapped),
                          color.value_or(theme.colors.on_surface), false);
}

export [[huxerui::composable]]
View MonoLine(std::string text, float size = kFontSmall, std::optional<Color> color = std::nullopt) {
    const ThemeSpec &theme = UseTheme();
    const float snapped = size >= kFontBody ? kFontBody : kFontSmall;
    return makeStyledText(std::move(text), TextRole::Body, Font::Monospace(snapped),
                          color.value_or(theme.colors.on_surface), true);
}

export [[huxerui::composable]]
View Caption(std::string text, std::optional<Color> color = std::nullopt) {
    const ThemeSpec &theme = UseTheme();
    return makeStyledText(std::move(text), TextRole::Label, Font::System(kFontSmall),
                          color.value_or(theme.colors.on_surface_variant), false);
}

export [[huxerui::composable]]
View CaptionLine(std::string text, std::optional<Color> color = std::nullopt) {
    const ThemeSpec &theme = UseTheme();
    return makeStyledText(std::move(text), TextRole::Label, Font::System(kFontSmall),
                          color.value_or(theme.colors.on_surface_variant), true);
}

export [[huxerui::composable]]
View ErrorText(std::string text) {
    const ThemeSpec &theme = UseTheme();
    return Text(std::move(text), TextRole::Label)
        .Style(TextStyle{.font = Font::System(kFontSmall),
                         .foreground = theme.colors.error});
}

// ── button emphasis hierarchy ───────────────────────────────────────────────

export [[huxerui::composable]]
View TonalBtn(View button, bool compact = false) {
    const ThemeSpec &theme = UseTheme();
    ButtonStyle style;
    style.normal = {
        .background = theme.colors.secondary_container,
        .corner_radii = CornerRadii{8.0F},
    };
    style.label_style = TextStyle{
        Font::FromFamily(theme.typography.family, compact ? kFontSmall : kFontBody)
            .WithWeight(FontWeight::Medium),
        theme.colors.on_secondary_container};
    style.disabled = {
        .background = withAlpha(theme.colors.on_surface, 0.06F),
        .foreground = withAlpha(theme.colors.on_surface, 0.38F),
    };
    style.padding = compact ? EdgeInsets::Symmetric(10.0F, 5.0F)
                            : EdgeInsets::Symmetric(14.0F, 7.0F);
    style.minimum_width = 0.0F;
    style.minimum_height = compact ? 30.0F : 34.0F;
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
        .corner_radii = CornerRadii{8.0F},
    };
    style.label_style = TextStyle{
        Font::FromFamily(theme.typography.family, compact ? kFontSmall : kFontBody)
            .WithWeight(FontWeight::Medium),
        theme.colors.on_surface};
    style.disabled = {
        .background = Color::Transparent(),
        .foreground = withAlpha(theme.colors.on_surface, 0.38F),
        .border = Border{withAlpha(theme.colors.on_surface, 0.12F), 1.0F},
    };
    style.padding = compact ? EdgeInsets::Symmetric(10.0F, 5.0F)
                            : EdgeInsets::Symmetric(14.0F, 7.0F);
    style.minimum_width = 0.0F;
    style.minimum_height = compact ? 30.0F : 34.0F;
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
        .corner_radii = CornerRadii{8.0F},
    };
    style.label_style = TextStyle{
        Font::FromFamily(theme.typography.family, kFontBody).WithWeight(FontWeight::Medium), fg};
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
    return ProvideEnvironment(makeIconBtnStyle(theme, 18.0F, 30.0F, 28.0F),
                              std::move(icon_button));
}

export [[huxerui::composable]]
View DangerBtn(View button, bool filled_tonal = false) {
    const ThemeSpec &theme = UseTheme();
    const Tone err = toneOf(theme, ToneRole::Error);
    ButtonStyle style;
    style.normal = {
        .background = filled_tonal ? err.bg : Color::Transparent(),
        .corner_radii = CornerRadii{8.0F},
    };
    style.label_style = TextStyle{
        Font::FromFamily(theme.typography.family, kFontBody).WithWeight(FontWeight::Medium), err.fg};
    style.disabled = {
        .background = Color::Transparent(),
        .foreground = withAlpha(theme.colors.on_surface, 0.38F),
    };
    style.padding = filled_tonal ? EdgeInsets::Symmetric(14.0F, 7.0F)
                                 : EdgeInsets::Symmetric(10.0F, 6.0F);
    style.minimum_width = 0.0F;
    style.minimum_height = filled_tonal ? 34.0F : 32.0F;
    style.indication = md3Indication(err.fg, theme);
    return ProvideEnvironment(std::move(style), std::move(button));
}

// ── form controls & interactive rows ────────────────────────────────────────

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
    style.outlined.corner_radii = CornerRadii{8.0F};
    style.outlined.minimum_height = 36.0F;
    style.text_style = TextStyle{Font::FromFamily(theme.typography.family, kFontBody),
                                 theme.colors.on_surface};
    style.placeholder_style = TextStyle{Font::FromFamily(theme.typography.family, kFontBody),
                                        withAlpha(theme.colors.on_surface_variant, 0.72F)};
    style.padding = EdgeInsets::Symmetric(10.0F, 7.0F);
    style.leading_icon = theme.colors.on_surface_variant;
    style.leading_icon_size = 18.0F;
    style.icon_spacing = 8.0F;
    style.caret = theme.colors.primary;
    style.selection = withAlpha(theme.colors.primary, 0.24F);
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
            BodyStrong(std::move(label_text)),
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

export [[huxerui::composable]]
View InteractiveRow(View content, std::function<void()> on_click, bool selected = false) {
    const ThemeSpec &theme = UseTheme();
    auto hovered = UseState(false);
    const Color bg = selected ? theme.colors.surface_container_high
                              : (hovered.Get() ? theme.colors.surface_container
                                               : Color::Transparent());
    View row = Column { std::move(content) }
                   .With(CrossAlign(CrossAxisAlignment::Stretch), Background(bg),
                         CornerRadius(theme.shapes.medium))
                   .On<ViewEvents::Hover>([hovered](const HoverEvent &event) {
                       hovered = (event.type != HoverEventType::Leave);
                   });
    if (on_click) {
        row = std::move(row).OnClick(std::move(on_click));
    }
    return row;
}

// ── layout & card surfaces ──────────────────────────────────────────────────
// Never nest a bordered card inside a bordered card.

export [[huxerui::composable]]
View StyledScroll(View content) {
    return ScrollView(std::move(content)).With(ScrollBar());
}

export View Hairline() {
    return Divider();
}

export [[huxerui::composable]]
View Card(View content) {
    const ThemeSpec &theme = UseTheme();
    View styled = std::move(content);
    return std::move(styled).With(Padding(16.0F), Background(theme.colors.surface_container_low),
                                  CornerRadius(theme.shapes.large),
                                  Border{outlineSubtle(theme), 1.0F});
}

export [[huxerui::composable]]
View InsetSurface(View content) {
    const ThemeSpec &theme = UseTheme();
    View styled = std::move(content);
    return std::move(styled).With(Padding(12.0F), Background(theme.colors.surface_container),
                                  CornerRadius(theme.shapes.medium));
}

// Borderless elevated inset block (no highlight neon tints).
export [[huxerui::composable]]
View TonalCard(View content) {
    return InsetSurface(std::move(content));
}

export [[huxerui::composable]]
View DialogCard(View content) {
    const ThemeSpec &theme = UseTheme();
    const bool dark = theme.brightness == ThemeBrightness::Dark;
    View styled = std::move(content);
    return std::move(styled).With(
        Padding(22.0F),
        Background(dark ? theme.colors.surface_container_high : theme.colors.surface_container_low),
        CornerRadius(theme.shapes.extra_large),
        Shadow{Color::Rgb(0, 0, 0, dark ? 0.42F : 0.14F), {0.0F, 6.0F}, 20.0F, 0.0F},
        Border{outlineSubtle(theme), 1.0F});
}

// ── status & data display ───────────────────────────────────────────────────
// Tags belong strictly on abnormal states (warn / error / unsaved / failover / read-only).

export [[huxerui::composable]]
View StatusTag(std::string label, ToneRole role = ToneRole::Warn) {
    const ThemeSpec &theme = UseTheme();
    const Tone tone = toneOf(theme, role);
    return Row {
        Text(std::move(label), TextRole::Label)
            .Style(TextStyle{.font = Font::System(kFontSmall).WithWeight(FontWeight::Medium),
                             .foreground = tone.fg}),
    }.With(Padding(EdgeInsets::Symmetric(7.0F, 2.0F)),
           Background(tone.bg), CornerRadius(6.0F));
}

export [[huxerui::composable]]
View FactRow(std::string label, std::string value, bool danger = false) {
    const ThemeSpec &theme = UseTheme();
    return Row {
        Caption(std::move(label)).With(Frame{.width = 132.0F}),
        Mono(std::move(value), kFontSmall,
             danger ? theme.colors.error : theme.colors.on_surface)
            .With(Grow()),
    }.With(Spacing(12.0F), CrossAlign(CrossAxisAlignment::Center));
}

export [[huxerui::composable]]
View SectionTitle(std::string title, std::string note = {}) {
    const ThemeSpec &theme = UseTheme();
    return Column {
        Text(std::move(title), TextRole::Title)
            .Style(TextStyle{.font = Font::System(kFontTitle).WithWeight(FontWeight::SemiBold),
                             .foreground = theme.colors.on_surface}),
        note.empty() ? View{} : Caption(std::move(note)),
    }.With(Spacing(2.0F), CrossAlign(CrossAxisAlignment::Stretch));
}

export [[huxerui::composable]]
View PageHeadline(std::string title, std::string subtitle = {}) {
    return Column {
        DisplayText(std::move(title)),
        subtitle.empty() ? View{} : Caption(std::move(subtitle)),
    }.With(Spacing(2.0F), CrossAlign(CrossAxisAlignment::Stretch));
}

export [[huxerui::composable]]
View StatTile(std::string label, std::string value, std::string note = {}, bool danger = false,
              View footer = {}) {
    const ThemeSpec &theme = UseTheme();
    Views items;
    items.Add(Caption(std::move(label)));
    items.Add(DisplayText(std::move(value),
                          danger ? std::optional<Color>{theme.colors.error} : std::nullopt));
    if (!note.empty()) {
        items.Add(Caption(std::move(note)));
    }
    items.Add(std::move(footer));
    return Card(Column { std::move(items) }
                    .With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Stretch)));
}

export [[huxerui::composable]]
View EmptyState(Ico which, std::string title, std::string description = {}, View action = {}) {
    const ThemeSpec &theme = UseTheme();
    Views items;
    items.Add(glyph(which, 20.0F, theme.colors.on_surface_variant));
    items.Add(BodyStrong(std::move(title)));
    if (!description.empty()) {
        items.Add(Caption(std::move(description)));
    }
    items.Add(std::move(action));
    return Column { std::move(items) }
        .With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center), Padding(24.0F));
}

// ── structure-matching loading skeletons ────────────────────────────────────

namespace {
View SkeletonRowCard() {
    return Card(Row {
        Column {
            skel::SkeletonBox(180.0F, 15.0F),
            skel::SkeletonBox(320.0F, 12.0F),
        }.With(Spacing(8.0F), Grow(), CrossAlign(CrossAxisAlignment::Start)),
        skel::SkeletonBox(72.0F, 28.0F),
    }.With(Spacing(14.0F), CrossAlign(CrossAxisAlignment::Center)));
}
} // namespace

export [[huxerui::composable]]
View PageSkeleton(std::size_t page) {
    Views rows;
    if (page == 0) {
        rows.Add(Row {
            skel::SkeletonBox(180.0F, 32.0F),
            Spacer().With(Grow()),
            skel::SkeletonBox(160.0F, 36.0F),
        }.With(CrossAlign(CrossAxisAlignment::Center)));
        rows.Add(skel::SkeletonBox(110.0F, 18.0F));
        rows.Add(Row {
            Card(Column {
                skel::SkeletonBox(120.0F, 18.0F),
                skel::SkeletonBox().With(Frame{.height = 42.0F}),
                skel::SkeletonBox().With(Frame{.height = 36.0F}),
                skel::SkeletonBox().With(Frame{.height = 84.0F}),
            }.With(Spacing(14.0F), CrossAlign(CrossAxisAlignment::Stretch))).With(Grow(3)),
            Card(Column {
                skel::SkeletonBox(110.0F, 18.0F),
                skel::SkeletonBox().With(Frame{.height = 90.0F}),
            }.With(Spacing(14.0F), CrossAlign(CrossAxisAlignment::Stretch)))
                .With(Frame{.width = 268.0F}),
        }.With(Spacing(14.0F), CrossAlign(CrossAxisAlignment::Start)));
        rows.Add(Card(Column {
            skel::SkeletonBox(140.0F, 15.0F),
            skel::SkeletonBox().With(Frame{.height = 148.0F}),
        }.With(Spacing(12.0F), CrossAlign(CrossAxisAlignment::Stretch))));
    } else if (page == 1) {
        rows.Add(Row {
            skel::SkeletonBox().With(Frame{.height = 36.0F}, Grow()),
            skel::SkeletonBox(180.0F, 36.0F),
            skel::SkeletonBox(96.0F, 34.0F),
        }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)));
        rows.Add(skel::SkeletonBox(145.0F, 18.0F));
        Views pair;
        for (int i = 0; i < 2; ++i) {
            pair.Add(Card(Column {
                skel::SkeletonBox(145.0F, 34.0F),
                skel::SkeletonBox().With(Frame{.height = 52.0F}),
                skel::SkeletonBox().With(Frame{.height = 40.0F}),
                skel::SkeletonBox(140.0F, 30.0F),
            }.With(Spacing(12.0F), CrossAlign(CrossAxisAlignment::Stretch))).With(Grow()));
        }
        rows.Add(Row { std::move(pair) }.With(Spacing(14.0F), CrossAlign(CrossAxisAlignment::Start)));
    } else if (page == 3) {
        rows.Add(Row {
            skel::SkeletonBox().With(Frame{.height = 36.0F}, Grow()),
            skel::SkeletonBox(140.0F, 36.0F),
            skel::SkeletonBox(140.0F, 36.0F),
        }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Center)));
        for (int i = 0; i < 6; ++i) {
            rows.Add(skel::SkeletonBox().With(Frame{.height = 42.0F}));
        }
    } else if (page == 5) {
        rows.Add(Row {
            Column {
                skel::SkeletonBox(160.0F, 34.0F),
                skel::SkeletonBox(160.0F, 34.0F),
                skel::SkeletonBox(160.0F, 34.0F),
                skel::SkeletonBox(160.0F, 34.0F),
            }.With(Spacing(6.0F)),
            Column {
                skel::SkeletonBox(200.0F, 18.0F),
                skel::SkeletonBox().With(Frame{.height = 48.0F}),
                skel::SkeletonBox().With(Frame{.height = 48.0F}),
                skel::SkeletonBox().With(Frame{.height = 48.0F}),
            }.With(Spacing(12.0F), Grow(), CrossAlign(CrossAxisAlignment::Stretch)),
        }.With(Spacing(20.0F), CrossAlign(CrossAxisAlignment::Start)));
    } else {
        rows.Add(Row {
            skel::SkeletonBox().With(Frame{.height = 36.0F}, Grow()),
            skel::SkeletonBox(110.0F, 34.0F),
        }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Center)));
        rows.Add(SkeletonRowCard());
        rows.Add(SkeletonRowCard());
        rows.Add(SkeletonRowCard());
    }
    return skel::SkeletonGroup(
        Column { std::move(rows) }
            .With(Spacing(14.0F), CrossAlign(CrossAxisAlignment::Stretch)));
}
