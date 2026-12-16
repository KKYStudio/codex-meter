#import <AppKit/AppKit.h>
static NSColor *rgb(unsigned c) {
    return [NSColor colorWithSRGBRed:((c>>16)&255)/255.0 green:((c>>8)&255)/255.0 blue:(c&255)/255.0 alpha:1];
}
static void arc(CGFloat end, unsigned color) {
    NSBezierPath *p = [NSBezierPath bezierPath];
    [p appendBezierPathWithArcWithCenter:NSMakePoint(512,451) radius:268 startAngle:205 endAngle:end clockwise:YES];
    p.lineCapStyle=NSLineCapStyleRound;
    p.lineWidth=66;
    [rgb(color) setStroke];
    [p stroke];
}
int main(void) {
    @autoreleasepool {
        for (int size=16;size<=512;size*=2) {
            if (size==64) continue;
            for (int scale=1;scale<=2;scale++) @autoreleasepool {
                int n=size*scale;
                NSBitmapImageRep *rep = [[NSBitmapImageRep alloc] initWithBitmapDataPlanes:NULL pixelsWide:n pixelsHigh:n
                    bitsPerSample:8 samplesPerPixel:4 hasAlpha:YES isPlanar:NO colorSpaceName:NSDeviceRGBColorSpace bytesPerRow:0 bitsPerPixel:0];
                [NSGraphicsContext saveGraphicsState];
                NSGraphicsContext.currentContext=[NSGraphicsContext graphicsContextWithBitmapImageRep:rep];
                CGContextScaleCTM(NSGraphicsContext.currentContext.CGContext,n/1024.,n/1024.);
                NSBezierPath *base=[NSBezierPath bezierPathWithRoundedRect:NSMakeRect(96,96,832,832) xRadius:192 yRadius:192];
                NSGradient *gradient=[[NSGradient alloc] initWithStartingColor:rgb(0x16897D) endingColor:rgb(0x073E3C)];
                [gradient drawInBezierPath:base angle:265];
                arc(-25,0x3B9990);
                arc(60,0xB6F5D6);
                NSBezierPath *p=[NSBezierPath bezierPath];
                [p moveToPoint:NSMakePoint(512,451)];
                [p lineToPoint:NSMakePoint(657,570)];
                p.lineCapStyle=NSLineCapStyleRound;
                p.lineWidth=59;
                [NSColor.whiteColor setStroke]; [p stroke];
                [NSColor.whiteColor setFill];
                [[NSBezierPath bezierPathWithOvalInRect:NSMakeRect(454,393,116,116)] fill];
                [[NSBezierPath bezierPathWithRoundedRect:NSMakeRect(415,270,194,35) xRadius:17 yRadius:17] fill];
                [NSGraphicsContext restoreGraphicsState];
                NSString *name=[NSString stringWithFormat:@"build/Meter.iconset/icon_%dx%d%@.png",size,size,scale==1?@"":@"@2x"];
                if (![[rep representationUsingType:NSBitmapImageFileTypePNG properties:@{}] writeToFile:name atomically:YES]) return 1;
            }
        }
    }
    return 0;
}
