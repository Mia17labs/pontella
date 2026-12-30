#import <AppKit/AppKit.h>
#include "mac.h"

// These CoreGraphics classes have no public headers. Mirroring must work without them.
@protocol PontellaDescriptor
@property(copy) NSString *name;
@property(strong) dispatch_queue_t queue;
@property uint32_t maxPixelsWide, maxPixelsHigh, vendorID, productID, serialNum;
@property CGSize sizeInMillimeters;
@end
@protocol PontellaMode
- (instancetype)initWithWidth:(NSUInteger)w height:(NSUInteger)h refreshRate:(double)hz;
@end
@protocol PontellaSettings
@property(copy) NSArray *modes;
@property unsigned int hiDPI;
@end
@protocol PontellaVirtual
- (instancetype)initWithDescriptor:(id)descriptor;
- (BOOL)applySettings:(id)settings;
@property(readonly) CGDirectDisplayID displayID;
@end

bool Mac::hasVirtualDisplays()
{
    const Class d = NSClassFromString(@"CGVirtualDisplayDescriptor");
    const Class v = NSClassFromString(@"CGVirtualDisplay");
    const Class a = NSClassFromString(@"CGVirtualDisplaySettings");
    const Class m = NSClassFromString(@"CGVirtualDisplayMode");
    for (NSString *s in @[@"setName:", @"setQueue:", @"setMaxPixelsWide:", @"setMaxPixelsHigh:",
                          @"setVendorID:", @"setProductID:", @"setSerialNum:", @"setSizeInMillimeters:"])
        if (![d instancesRespondToSelector:NSSelectorFromString(s)]) return false;
    return [v instancesRespondToSelector:@selector(initWithDescriptor:)] &&
           [v instancesRespondToSelector:@selector(applySettings:)] &&
           [v instancesRespondToSelector:@selector(displayID)] &&
           [m instancesRespondToSelector:@selector(initWithWidth:height:refreshRate:)] &&
           [a instancesRespondToSelector:@selector(setModes:)] &&
           [a instancesRespondToSelector:@selector(setHiDPI:)];
}

Mac::Display Mac::createVirtual(int index, const Monitor &m)
{
    if (!hasVirtualDisplays() || index < 0 || index >= Monitor::Max || m.w < 320 || m.h < 320 ||
        m.w > 8192 || m.h > 8192 || m.w * m.h > 16777216) return {};
    @try {
        id<PontellaDescriptor> d = [NSClassFromString(@"CGVirtualDisplayDescriptor") new];
        d.name = [NSString stringWithFormat:@"Pontella-%d", index + 1];
        d.queue = dispatch_get_main_queue();
        d.vendorID = 0x5054;
        d.productID = 0x100 + index;
        // macOS restores the previous mode for the same display, even at a different resolution.
        d.serialNum = (quint32(index + 1) << 28) | (quint32(m.w) << 14) | quint32(m.h);
        d.maxPixelsWide = m.w;
        d.maxPixelsHigh = m.h;
        d.sizeInMillimeters = CGSizeMake(m.w * 25.4 / 110, m.h * 25.4 / 110);
        id<PontellaVirtual> v = [(id<PontellaVirtual>)[NSClassFromString(@"CGVirtualDisplay") alloc] initWithDescriptor:d];
        id<PontellaMode> mode = [(id<PontellaMode>)[NSClassFromString(@"CGVirtualDisplayMode") alloc]
            initWithWidth:m.w height:m.h refreshRate:60.0];
        if (!v || !mode) return {};
        id<PontellaSettings> settings = [NSClassFromString(@"CGVirtualDisplaySettings") new];
        settings.hiDPI = 0;
        settings.modes = @[mode];
        if (![v applySettings:settings] || !v.displayID) return {};
        // The display disappears when the session releases its last reference.
        return {v.displayID, QSize(m.w, m.h), std::shared_ptr<void>((__bridge_retained void *)v,
            [](void *p) { CFRelease(p); })};
    } @catch (NSException *) {
        return {};
    }
}
