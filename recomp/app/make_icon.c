// Generic app icon for the "PES 6" app made by recomp/app/build_app.py: a football on a striped pitch, drawn here
// with CoreGraphics. No logo, artwork or file from the game is used.
// usage: make_icon <out.png> [size]      (build: clang -O2 make_icon.c -framework CoreGraphics -framework ImageIO
//                                          -framework CoreFoundation -o make_icon)
#include <CoreGraphics/CoreGraphics.h>
#include <ImageIO/ImageIO.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void pentagon(CGContextRef c, double cx, double cy, double r, double rot)
{
    for (int i = 0; i < 5; i++) {
        double a = rot + i * 2.0 * M_PI / 5.0;
        if (i == 0) CGContextMoveToPoint(c, cx + r * cos(a), cy + r * sin(a));
        else CGContextAddLineToPoint(c, cx + r * cos(a), cy + r * sin(a));
    }
    CGContextClosePath(c);
}

int main(int argc, char **argv)
{
    if (argc < 2) { fprintf(stderr, "usage: make_icon <out.png> [size]\n"); return 2; }
    const int size = argc > 2 ? atoi(argv[2]) : 1024;
    const double s = size / 1024.0;
    CGColorSpaceRef rgb = CGColorSpaceCreateDeviceRGB();
    CGContextRef c = CGBitmapContextCreate(NULL, size, size, 8, 0, rgb, kCGImageAlphaPremultipliedLast);
    CGContextScaleCTM(c, s, s);
    CGContextSetShouldAntialias(c, true);

    // pitch: rounded square (macOS icon grid: 824 px body, 100 px margin), mown stripes, a centre line
    CGRect body = CGRectMake(100, 100, 824, 824);
    CGPathRef shape = CGPathCreateWithRoundedRect(body, 185, 185, NULL);
    CGContextSaveGState(c);
    CGContextAddPath(c, shape);
    CGContextClip(c);
    for (int i = 0; i < 8; i++) {
        if (i % 2) CGContextSetRGBFillColor(c, 0.16, 0.55, 0.24, 1);
        else CGContextSetRGBFillColor(c, 0.20, 0.62, 0.28, 1);
        CGContextFillRect(c, CGRectMake(100 + i * 103, 100, 103, 824));
    }
    CGContextSetRGBStrokeColor(c, 1, 1, 1, 0.55);
    CGContextSetLineWidth(c, 14);
    CGContextStrokeEllipseInRect(c, CGRectMake(512 - 330, 512 - 330, 660, 660));
    CGContextMoveToPoint(c, 100, 512); CGContextAddLineToPoint(c, 924, 512);
    CGContextStrokePath(c);
    CGContextRestoreGState(c);

    // ball: shadow, white disc with a soft edge, pentagons and seams
    const double R = 255, cx = 512, cy = 512;
    CGContextSaveGState(c);
    CGContextSetShadowWithColor(c, CGSizeMake(0, -18), 30, CGColorCreateGenericRGB(0, 0, 0, 0.45));
    CGContextSetRGBFillColor(c, 1, 1, 1, 1);
    CGContextFillEllipseInRect(c, CGRectMake(cx - R, cy - R, 2 * R, 2 * R));
    CGContextRestoreGState(c);

    CGContextSaveGState(c);
    CGContextAddEllipseInRect(c, CGRectMake(cx - R, cy - R, 2 * R, 2 * R));
    CGContextClip(c);
    CGFloat comps[] = {1, 1, 1, 1, 0.80, 0.82, 0.86, 1};
    CGFloat locs[] = {0.55, 1.0};
    CGGradientRef g = CGGradientCreateWithColorComponents(rgb, comps, locs, 2);
    CGContextDrawRadialGradient(c, g, CGPointMake(cx - 60, cy + 70), 0, CGPointMake(cx, cy), R, 0);
    CGGradientRelease(g);

    const double up = M_PI / 2, pr = 88, outer = 0.93 * R, opr = 82;
    CGContextSetRGBFillColor(c, 0.10, 0.11, 0.13, 1);
    pentagon(c, cx, cy, pr, up);
    CGContextFillPath(c);
    CGContextSetRGBStrokeColor(c, 0.10, 0.11, 0.13, 1);
    CGContextSetLineWidth(c, 9);
    CGContextSetLineCap(c, kCGLineCapRound);
    for (int i = 0; i < 5; i++) {
        double a = up + i * 2.0 * M_PI / 5.0;
        double ox = cx + outer * cos(a), oy = cy + outer * sin(a);
        pentagon(c, ox, oy, opr, a + M_PI);   // pointing back at the centre
        CGContextFillPath(c);
        // seam from the central vertex to the outer pentagon
        CGContextMoveToPoint(c, cx + pr * cos(a), cy + pr * sin(a));
        CGContextAddLineToPoint(c, ox - opr * cos(a), oy - opr * sin(a));
        // seam between this outer pentagon and the next one (the outer edge of the hexagon between them)
        double b = a + 2.0 * M_PI / 5.0;
        double nx = cx + outer * cos(b), ny = cy + outer * sin(b);
        double va = a + M_PI + 2.0 * 2.0 * M_PI / 5.0, vb = b + M_PI + 3.0 * 2.0 * M_PI / 5.0;
        CGContextMoveToPoint(c, ox + opr * cos(va), oy + opr * sin(va));
        CGContextAddLineToPoint(c, nx + opr * cos(vb), ny + opr * sin(vb));
        CGContextStrokePath(c);
    }
    CGContextRestoreGState(c);
    CGContextSetRGBStrokeColor(c, 0.10, 0.11, 0.13, 0.35);
    CGContextSetLineWidth(c, 4);
    CGContextStrokeEllipseInRect(c, CGRectMake(cx - R, cy - R, 2 * R, 2 * R));

    CGImageRef img = CGBitmapContextCreateImage(c);
    CFURLRef url = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)argv[1], (CFIndex)strlen(argv[1]), false);
    CGImageDestinationRef d = CGImageDestinationCreateWithURL(url, CFSTR("public.png"), 1, NULL);
    if (!d) { fprintf(stderr, "cannot write %s\n", argv[1]); return 1; }
    CGImageDestinationAddImage(d, img, NULL);
    const bool ok = CGImageDestinationFinalize(d);
    CFRelease(d); CFRelease(url); CGImageRelease(img); CGContextRelease(c); CGPathRelease(shape); CGColorSpaceRelease(rgb);
    return ok ? 0 : 1;
}
