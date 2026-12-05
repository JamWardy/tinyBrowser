// Drawing the display list with CoreGraphics and CoreText.

#import <AppKit/AppKit.h>
#import <CoreGraphics/CoreGraphics.h>

#include <algorithm>
#include <cmath>
#include <tuple>
#include <vector>

#include "platform/internal.h"
#include "platform/platform.h"

namespace platform {

namespace {

CGColorRef cg_colour(const paint::Colour& c) {
    return CGColorCreateSRGB(c.r / 255.0, c.g / 255.0, c.b / 255.0, c.a);
}

void set_fill(CGContextRef context, const paint::Colour& c) {
    CGContextSetRGBFillColor(context, c.r / 255.0, c.g / 255.0, c.b / 255.0, c.a);
}

void set_stroke(CGContextRef context, const paint::Colour& c) {
    CGContextSetRGBStrokeColor(context, c.r / 255.0, c.g / 255.0, c.b / 255.0, c.a);
}

// A rectangle with each corner rounded by its own radius, shrunk so
// neighbouring radii never overlap, as CSS Backgrounds 3 says.
CGPathRef rounded_rect(paint::Rect r, paint::Radii radii) {
    double scale = 1;
    auto fit = [&](double a, double b, double side) {
        if (a + b > side && a + b > 0) scale = std::min(scale, side / (a + b));
    };
    fit(radii[0], radii[1], r.width);
    fit(radii[3], radii[2], r.width);
    fit(radii[0], radii[3], r.height);
    fit(radii[1], radii[2], r.height);
    for (double& radius : radii) radius = std::max(0.0, radius * scale);

    CGMutablePathRef path = CGPathCreateMutable();
    double x0 = r.x, y0 = r.y, x1 = r.x + r.width, y1 = r.y + r.height;
    CGPathMoveToPoint(path, nullptr, x0 + radii[0], y0);
    CGPathAddArcToPoint(path, nullptr, x1, y0, x1, y0 + radii[1], radii[1]);
    CGPathAddArcToPoint(path, nullptr, x1, y1, x1 - radii[2], y1, radii[2]);
    CGPathAddArcToPoint(path, nullptr, x0, y1, x0, y1 - radii[3], radii[3]);
    CGPathAddArcToPoint(path, nullptr, x0, y0, x0 + radii[0], y0, radii[0]);
    CGPathCloseSubpath(path);
    return path;
}

bool has_radius(const paint::Radii& radii) {
    return std::any_of(radii.begin(), radii.end(), [](double r) { return r > 0; });
}

void fill_rect(CGContextRef context, const paint::FillRect& f) {
    set_fill(context, f.colour);
    if (!has_radius(f.radii)) {
        CGContextFillRect(context, CGRectMake(f.rect.x, f.rect.y, f.rect.width, f.rect.height));
        return;
    }
    CGPathRef path = rounded_rect(f.rect, f.radii);
    CGContextAddPath(context, path);
    CGContextFillPath(context);
    CGPathRelease(path);
}

void dash_for(CGContextRef context, css::BorderStyle style, double width) {
    if (style == css::BorderStyle::Dashed) {
        CGFloat dash[] = {static_cast<CGFloat>(width * 3), static_cast<CGFloat>(width * 3)};
        CGContextSetLineDash(context, 0, dash, 2);
    } else if (style == css::BorderStyle::Dotted) {
        CGFloat dash[] = {static_cast<CGFloat>(width), static_cast<CGFloat>(width)};
        CGContextSetLineDash(context, 0, dash, 2);
    } else {
        CGContextSetLineDash(context, 0, nullptr, 0);
    }
}

void draw_border(CGContextRef context, const paint::DrawBorder& b) {
    const auto& w = b.widths;
    paint::Rect r = b.rect;
    bool uniform = w[0] == w[1] && w[1] == w[2] && w[2] == w[3] && b.colours[0] == b.colours[1] &&
                   b.colours[1] == b.colours[2] && b.colours[2] == b.colours[3] && b.styles[0] == b.styles[1] &&
                   b.styles[1] == b.styles[2] && b.styles[2] == b.styles[3];
    CGContextSaveGState(context);
    if (uniform && w[0] > 0) {
        // One stroke along the middle of the border, so rounded corners
        // follow the radii.
        double half = w[0] / 2;
        paint::Radii inner = b.radii;
        for (double& radius : inner) radius = std::max(0.0, radius - half);
        set_stroke(context, b.colours[0]);
        if (b.styles[0] == css::BorderStyle::Double) {
            // Two lines a third of the width each, a third apart.
            double third = w[0] / 3;
            CGContextSetLineWidth(context, third);
            for (double inset : {third / 2, w[0] - third / 2}) {
                paint::Radii radii = b.radii;
                for (double& radius : radii) radius = std::max(0.0, radius - inset);
                CGPathRef path = rounded_rect({r.x + inset, r.y + inset, r.width - 2 * inset, r.height - 2 * inset}, radii);
                CGContextAddPath(context, path);
                CGContextStrokePath(context);
                CGPathRelease(path);
            }
        } else {
            CGContextSetLineWidth(context, w[0]);
            dash_for(context, b.styles[0], w[0]);
            CGPathRef path = rounded_rect({r.x + half, r.y + half, r.width - w[0], r.height - w[0]}, inner);
            CGContextAddPath(context, path);
            CGContextStrokePath(context);
            CGPathRelease(path);
        }
        CGContextRestoreGState(context);
        return;
    }
    // Sides that differ are drawn one at a time, each a trapezoid
    // mitred at the corners; rounded corners are drawn square.
    double x0 = r.x, y0 = r.y, x1 = r.x + r.width, y1 = r.y + r.height;
    CGPoint outer[4] = {{x0, y0}, {x1, y0}, {x1, y1}, {x0, y1}};
    CGPoint inner[4] = {{x0 + w[3], y0 + w[0]}, {x1 - w[1], y0 + w[0]}, {x1 - w[1], y1 - w[2]}, {x0 + w[3], y1 - w[2]}};
    for (int side = 0; side < 4; side++) {
        if (w[side] <= 0) continue;
        int next = (side + 1) % 4;
        if (b.styles[side] == css::BorderStyle::Dashed || b.styles[side] == css::BorderStyle::Dotted) {
            CGPoint a = {(outer[side].x + inner[side].x) / 2, (outer[side].y + inner[side].y) / 2};
            CGPoint z = {(outer[next].x + inner[next].x) / 2, (outer[next].y + inner[next].y) / 2};
            set_stroke(context, b.colours[side]);
            CGContextSetLineWidth(context, w[side]);
            dash_for(context, b.styles[side], w[side]);
            CGContextMoveToPoint(context, a.x, a.y);
            CGContextAddLineToPoint(context, z.x, z.y);
            CGContextStrokePath(context);
            continue;
        }
        set_fill(context, b.colours[side]);
        auto between = [](CGPoint a, CGPoint z, double t) {
            return CGPoint{a.x + (z.x - a.x) * t, a.y + (z.y - a.y) * t};
        };
        // A double border is its outer and inner thirds.
        std::vector<std::pair<double, double>> bands = {{0, 1}};
        if (b.styles[side] == css::BorderStyle::Double) bands = {{0, 1.0 / 3}, {2.0 / 3, 1}};
        for (auto [from, to] : bands) {
            CGPoint a = between(outer[side], inner[side], from), z = between(outer[next], inner[next], from);
            CGPoint c = between(outer[next], inner[next], to), d = between(outer[side], inner[side], to);
            CGContextMoveToPoint(context, a.x, a.y);
            CGContextAddLineToPoint(context, z.x, z.y);
            CGContextAddLineToPoint(context, c.x, c.y);
            CGContextAddLineToPoint(context, d.x, d.y);
            CGContextClosePath(context);
            CGContextFillPath(context);
        }
    }
    CGContextRestoreGState(context);
}

void set_fill_ns(CGContextRef context, NSColor* colour) {
    NSColor* rgb = [colour colorUsingColorSpace:NSColorSpace.sRGBColorSpace];
    CGContextSetRGBFillColor(context, rgb.redComponent, rgb.greenComponent, rgb.blueComponent, rgb.alphaComponent);
}

void set_stroke_ns(CGContextRef context, NSColor* colour) {
    NSColor* rgb = [colour colorUsingColorSpace:NSColorSpace.sRGBColorSpace];
    CGContextSetRGBStrokeColor(context, rgb.redComponent, rgb.greenComponent, rgb.blueComponent, rgb.alphaComponent);
}

// The icon for an image that can't be shown: a picture with a torn
// corner, in greys, drawn here rather than taken from Chrome's.
void draw_broken_image(CGContextRef context, paint::Rect r) {
    double s = std::min(r.width, r.height) / 16;
    CGContextTranslateCTM(context, r.x, r.y);
    CGContextScaleCTM(context, s, s);
    CGContextSetRGBFillColor(context, 1, 1, 1, 1);
    CGContextSetRGBStrokeColor(context, 0.55, 0.55, 0.55, 1);
    CGContextSetLineWidth(context, 1);
    // The frame, its top-right corner torn off.
    CGContextMoveToPoint(context, 1.5, 1.5);
    CGContextAddLineToPoint(context, 10.5, 1.5);
    CGContextAddLineToPoint(context, 14.5, 5.5);
    CGContextAddLineToPoint(context, 14.5, 14.5);
    CGContextAddLineToPoint(context, 1.5, 14.5);
    CGContextClosePath(context);
    CGContextDrawPath(context, kCGPathFillStroke);
    CGContextMoveToPoint(context, 10.5, 1.5);
    CGContextAddLineToPoint(context, 10.5, 5.5);
    CGContextAddLineToPoint(context, 14.5, 5.5);
    CGContextStrokePath(context);
    // A hill and a sun.
    CGContextSetRGBFillColor(context, 0.45, 0.65, 0.4, 1);
    CGContextMoveToPoint(context, 2, 14);
    CGContextAddLineToPoint(context, 6, 9);
    CGContextAddLineToPoint(context, 9, 12);
    CGContextAddLineToPoint(context, 11, 10);
    CGContextAddLineToPoint(context, 14, 14);
    CGContextClosePath(context);
    CGContextFillPath(context);
    CGContextSetRGBFillColor(context, 0.85, 0.6, 0.3, 1);
    CGContextFillEllipseInRect(context, CGRectMake(4, 4, 3, 3));
}

// A checkbox: a rounded square with a grey border, filled with the
// accent colour and a white tick when checked. A radio: a circle, with
// a white dot when checked.
void draw_control(CGContextRef context, const paint::DrawControl& c) {
    using Kind = paint::DrawControl::Kind;
    CGContextSaveGState(context);
    if (c.disabled) CGContextSetAlpha(context, 0.5);
    paint::Rect r = c.rect;
    if (c.kind == Kind::BrokenImage) {
        draw_broken_image(context, c.rect);
        CGContextRestoreGState(context);
        return;
    }
    if (c.kind == Kind::SelectArrow) {
        // A small chevron, centred in its space.
        double cx = r.x + r.width / 2, cy = r.y + r.height / 2;
        set_stroke(context, c.colour);
        CGContextSetLineWidth(context, 1.5);
        CGContextMoveToPoint(context, cx - 3.5, cy - 1.75);
        CGContextAddLineToPoint(context, cx, cy + 1.75);
        CGContextAddLineToPoint(context, cx + 3.5, cy - 1.75);
        CGContextStrokePath(context);
        CGContextRestoreGState(context);
        return;
    }
    double size = std::min(r.width, r.height);
    CGRect box = CGRectMake(r.x + (r.width - size) / 2 + 0.5, r.y + (r.height - size) / 2 + 0.5, size - 1, size - 1);
    CGPathRef path = c.kind == Kind::Radio ? CGPathCreateWithEllipseInRect(box, nullptr)
                                           : CGPathCreateWithRoundedRect(box, 2, 2, nullptr);
    if (c.checked) {
        set_fill_ns(context, NSColor.controlAccentColor);
        CGContextAddPath(context, path);
        CGContextFillPath(context);
        CGContextSetRGBFillColor(context, 1, 1, 1, 1);
        CGContextSetRGBStrokeColor(context, 1, 1, 1, 1);
        if (c.kind == Kind::Radio) {
            double dot = size * 0.4;
            CGContextFillEllipseInRect(context, CGRectMake(CGRectGetMidX(box) - dot / 2, CGRectGetMidY(box) - dot / 2,
                                                           dot, dot));
        } else {
            CGContextSetLineWidth(context, 1.75);
            CGContextSetLineCap(context, kCGLineCapRound);
            CGContextSetLineJoin(context, kCGLineJoinRound);
            double x = box.origin.x, y = box.origin.y, s = box.size.width;
            CGContextMoveToPoint(context, x + s * 0.22, y + s * 0.52);
            CGContextAddLineToPoint(context, x + s * 0.42, y + s * 0.72);
            CGContextAddLineToPoint(context, x + s * 0.78, y + s * 0.3);
            CGContextStrokePath(context);
        }
    } else {
        CGContextSetRGBFillColor(context, 1, 1, 1, 1);
        CGContextAddPath(context, path);
        CGContextFillPath(context);
        CGContextSetRGBStrokeColor(context, 0x76 / 255.0, 0x76 / 255.0, 0x76 / 255.0, 1);
        CGContextSetLineWidth(context, 1);
        CGContextAddPath(context, path);
        CGContextStrokePath(context);
    }
    CGPathRelease(path);
    CGContextRestoreGState(context);
}

// outline: auto: a 2px ring just outside the rectangle, in macOS's
// keyboard focus colour.
void draw_focus_ring(CGContextRef context, const paint::DrawFocusRing& f) {
    CGContextSaveGState(context);
    set_stroke_ns(context, NSColor.keyboardFocusIndicatorColor);
    CGContextSetLineWidth(context, 2);
    paint::Radii radii = f.radii;
    for (double& r : radii) r = r > 0 ? r + 1 : 0;
    CGPathRef path = rounded_rect({f.rect.x - 1, f.rect.y - 1, f.rect.width + 2, f.rect.height + 2}, radii);
    CGContextAddPath(context, path);
    CGContextStrokePath(context);
    CGPathRelease(path);
    CGContextRestoreGState(context);
}

}  // namespace

void draw(CGContextRef context, const paint::DisplayList& list, double scroll, double viewport_height, double top,
          double bottom) {
    // The view's y goes down, so text would come out upside down without
    // flipping it back.
    CGContextSetTextMatrix(context, CGAffineTransformMakeScale(1, -1));
    // How far each open fixed or sticky group moves what's in it.
    std::vector<double> shifts;
    double shift = 0;
    auto open_group = [&](double dy) {
        shifts.push_back(dy);
        shift += dy;
        top -= dy;
        bottom -= dy;
        CGContextSaveGState(context);
        CGContextTranslateCTM(context, 0, dy);
    };
    auto close_group = [&] {
        if (shifts.empty()) return;
        double dy = shifts.back();
        shifts.pop_back();
        shift -= dy;
        top += dy;
        bottom += dy;
        CGContextRestoreGState(context);
    };
    for (const paint::Command& command : list) {
        if (std::holds_alternative<paint::BeginFixed>(command)) {
            // Back by the scroll, so it's where it would be unscrolled.
            open_group(scroll - shift);
            continue;
        }
        if (auto* s = std::get_if<paint::BeginSticky>(&command)) {
            double view = scroll - shift;
            open_group(s->vertical.offset(view, view + viewport_height));
            continue;
        }
        if (std::holds_alternative<paint::EndFixed>(command) || std::holds_alternative<paint::EndSticky>(command)) {
            close_group();
            continue;
        }
        if (auto* f = std::get_if<paint::FillRect>(&command)) {
            if (f->rect.y > bottom || f->rect.y + f->rect.height < top) continue;
            fill_rect(context, *f);
        } else if (auto* b = std::get_if<paint::DrawBorder>(&command)) {
            if (b->rect.y > bottom || b->rect.y + b->rect.height < top) continue;
            draw_border(context, *b);
        } else if (auto* t = std::get_if<paint::DrawText>(&command)) {
            double size = font_metrics(t->font).ascent + font_metrics(t->font).descent;
            if (t->baseline + size < top || t->baseline - size > bottom) continue;
            CGColorRef colour = cg_colour(t->colour);
            CTLineRef line = make_line(t->text, t->font, colour);
            CGContextSetTextPosition(context, t->x, t->baseline);
            CTLineDraw(line, context);
            CFRelease(line);
            CGColorRelease(colour);
        } else if (auto* o = std::get_if<paint::BeginOpacity>(&command)) {
            CGContextSaveGState(context);
            CGContextSetAlpha(context, o->opacity);
            CGContextBeginTransparencyLayer(context, nullptr);
        } else if (std::holds_alternative<paint::EndOpacity>(command)) {
            CGContextEndTransparencyLayer(context);
            CGContextRestoreGState(context);
        } else if (auto* c = std::get_if<paint::BeginClip>(&command)) {
            CGContextSaveGState(context);
            if (has_radius(c->radii)) {
                CGPathRef path = rounded_rect(c->rect, c->radii);
                CGContextAddPath(context, path);
                CGContextClip(context);
                CGPathRelease(path);
            } else {
                CGContextClipToRect(context, CGRectMake(c->rect.x, c->rect.y, c->rect.width, c->rect.height));
            }
        } else if (std::holds_alternative<paint::EndClip>(command)) {
            CGContextRestoreGState(context);
        } else if (auto* c = std::get_if<paint::DrawControl>(&command)) {
            draw_control(context, *c);
        } else if (auto* f = std::get_if<paint::DrawFocusRing>(&command)) {
            draw_focus_ring(context, *f);
        } else if (auto* i = std::get_if<paint::DrawImage>(&command)) {
            if (i->rect.y > bottom || i->rect.y + i->rect.height < top) continue;
            CGImageRef image = image_ref(i->image);
            if (!image) continue;
            // CoreGraphics draws images bottom up, so the context is
            // flipped back for it.
            CGContextSaveGState(context);
            CGContextSetInterpolationQuality(context, kCGInterpolationHigh);
            CGContextTranslateCTM(context, i->rect.x, i->rect.y + i->rect.height);
            CGContextScaleCTM(context, 1, -1);
            CGContextDrawImage(context, CGRectMake(0, 0, i->rect.width, i->rect.height), image);
            CGContextRestoreGState(context);
        }
    }
}

}  // namespace platform
