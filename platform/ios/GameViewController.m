#import "GameViewController.h"

#include <string.h>
#include "ogs2_engine.h"

/* iOS 壳：手动内存管理，不用 ARC/AutoLayout/Swift。
   资源：bundle game/ 先加入、Documents/game/ 后加入（后加入优先），
   chs.pak 覆盖优先由核心保证。声音本阶段打桩（只记日志）。 */

static void audio_stub(void *user, int kind, const char *name,
                       const uint8_t *data, size_t size, int stop)
{
    (void)user;
    NSLog(@"audio kind=%d name=%s size=%lu stop=%d", kind, name,
          (unsigned long)(data ? size : 0), stop);
}

@interface GameViewController () {
    ogs2_engine *_engine;
    ogs2_atlas _atlas;
    NSMutableArray *_pakData;   /* 持有 pak 字节，引擎只借指针 */
    UIImageView *_imageView;
    UILabel *_msgLabel;
    UILabel *_nameLabel;
    UILabel *_statusLabel;
    UIView *_menuPanel;
    NSMutableArray *_choiceButtons;
    CADisplayLink *_link;
    CFTimeInterval _lastTime;
    uint32_t *_rgba;
}
@end

@implementation GameViewController

- (ogs2_pak_kind)kindForName:(NSString *)name
{
    NSString *base = [[name lastPathComponent] uppercaseString];
    if ([base hasSuffix:@".PAK"])
        base = [base substringToIndex:[base length] - 4];
    if ([base isEqualToString:@"SCR"]) return OGS2_PAK_SCR;
    if ([base isEqualToString:@"GRP"]) return OGS2_PAK_GRP;
    if ([base isEqualToString:@"BGM"]) return OGS2_PAK_BGM;
    if ([base isEqualToString:@"SE"]) return OGS2_PAK_SE;
    if ([base isEqualToString:@"VOICE"]) return OGS2_PAK_VOICE;
    if ([base isEqualToString:@"CHS"]) return OGS2_PAK_CHS;
    return OGS2_PAK_OTHER;
}

- (void)loadPaksFromDir:(NSString *)dir
{
    NSFileManager *fm = [NSFileManager defaultManager];
    NSArray *files = [fm contentsOfDirectoryAtPath:dir error:NULL];
    NSString *file;
    for (file in files) {
        NSString *path = [dir stringByAppendingPathComponent:file];
        NSData *data;
        BOOL isDir = NO;
        if (![fm fileExistsAtPath:path isDirectory:&isDir] || isDir)
            continue;
        if ([[file lowercaseString] isEqualToString:@"font.atlas"]) {
            data = [NSData dataWithContentsOfFile:path];
            if (data)
                ogs2_atlas_load([data bytes], [data length], &_atlas);
            continue;
        }
        data = [NSData dataWithContentsOfFile:path];
        if (!data || [data length] < 0x1C)
            continue;
        if (memcmp([data bytes], "GswSys PACK 2.0", 15) != 0)
            continue; /* 只认 PAK，散文件/存档跳过 */
        [_pakData addObject:data];
        ogs2_engine_add_pak(_engine, [self kindForName:file],
                            [data bytes], [data length]);
    }
}

- (void)viewDidLoad
{
    NSString *docs;
    UITapGestureRecognizer *tap;
    UIButton *menuBtn;
    [super viewDidLoad];
    [[self view] setBackgroundColor:[UIColor blackColor]];
    _pakData = [[NSMutableArray alloc] init];
    _choiceButtons = [[NSMutableArray alloc] init];
    _rgba = (uint32_t *)malloc(OGS2_LOGICAL_W * OGS2_LOGICAL_H * 4);
    _engine = ogs2_engine_new();
    ogs2_engine_set_audio_cb(_engine, audio_stub, NULL);

    /* bundle 先、Documents 后：后加入的同类包优先，数据目录覆盖内置 */
    [self loadPaksFromDir:[[[NSBundle mainBundle] resourcePath]
                              stringByAppendingPathComponent:@"game"]];
    docs = [NSSearchPathForDirectoriesInDomains(NSDocumentDirectory,
                                                NSUserDomainMask, YES)
               objectAtIndex:0];
    [self loadPaksFromDir:[docs stringByAppendingPathComponent:@"game"]];
    if (_atlas.data)
        ogs2_engine_set_atlas(_engine, &_atlas);
    ogs2_engine_start(_engine);

    _imageView = [[UIImageView alloc] initWithFrame:[[self view] bounds]];
    [_imageView setContentMode:UIViewContentModeScaleAspectFit];
    [_imageView setBackgroundColor:[UIColor blackColor]];
    [[self view] addSubview:_imageView];

    _msgLabel = [[UILabel alloc] initWithFrame:CGRectZero];
    [_msgLabel setTextColor:[UIColor whiteColor]];
    [_msgLabel setBackgroundColor:[UIColor clearColor]];
    [_msgLabel setNumberOfLines:0];
    [_msgLabel setFont:[UIFont systemFontOfSize:20]];
    [[self view] addSubview:_msgLabel];

    _nameLabel = [[UILabel alloc] initWithFrame:CGRectZero];
    [_nameLabel setTextColor:[UIColor colorWithRed:0.94 green:0.90 blue:0.90 alpha:1]];
    [_nameLabel setBackgroundColor:[UIColor clearColor]];
    [_nameLabel setFont:[UIFont systemFontOfSize:20]];
    [[self view] addSubview:_nameLabel];

    _statusLabel = [[UILabel alloc] initWithFrame:CGRectZero];
    [_statusLabel setTextColor:[UIColor yellowColor]];
    [_statusLabel setBackgroundColor:[UIColor clearColor]];
    [_statusLabel setNumberOfLines:0];
    [_statusLabel setTextAlignment:NSTextAlignmentCenter];
    [[self view] addSubview:_statusLabel];

    menuBtn = [UIButton buttonWithType:UIButtonTypeRoundedRect];
    [menuBtn setTitle:@"菜单" forState:UIControlStateNormal];
    [menuBtn setFrame:CGRectMake(0, 0, 64, 36)];
    [menuBtn addTarget:self action:@selector(toggleMenu)
      forControlEvents:UIControlEventTouchUpInside];
    [[self view] addSubview:menuBtn];

    tap = [[UITapGestureRecognizer alloc] initWithTarget:self
                                                  action:@selector(onTap:)];
    [[self view] addGestureRecognizer:tap];
    [tap release];

    _link = [CADisplayLink displayLinkWithTarget:self
                                        selector:@selector(frame:)];
    [_link addToRunLoop:[NSRunLoop mainRunLoop] forMode:NSDefaultRunLoopMode];
    _lastTime = CACurrentMediaTime();
}

- (CGRect)gameRect
{
    CGRect bounds = [[self view] bounds];
    CGFloat scale;
    if (ogs2_engine_settings(_engine)->scale == OGS2_SCALE_INTEGER) {
        scale = (CGFloat)(int)MIN(bounds.size.width / OGS2_LOGICAL_W,
                                  bounds.size.height / OGS2_LOGICAL_H);
        if (scale < 1)
            scale = MIN(bounds.size.width / OGS2_LOGICAL_W,
                        bounds.size.height / OGS2_LOGICAL_H);
    } else {
        scale = MIN(bounds.size.width / OGS2_LOGICAL_W,
                    bounds.size.height / OGS2_LOGICAL_H);
    }
    return CGRectMake((bounds.size.width - OGS2_LOGICAL_W * scale) / 2,
                      (bounds.size.height - OGS2_LOGICAL_H * scale) / 2,
                      OGS2_LOGICAL_W * scale, OGS2_LOGICAL_H * scale);
}

- (NSString *)decodeText:(const uint8_t *)bytes length:(size_t)len
{
    NSStringEncoding enc;
    NSString *s;
    switch (ogs2_engine_settings(_engine)->encoding) {
    case OGS2_ENCODING_CP936:
        enc = CFStringConvertEncodingToNSStringEncoding(
            kCFStringEncodingGB_18030_2000);
        break;
    case OGS2_ENCODING_UTF8:
        enc = NSUTF8StringEncoding;
        break;
    default:
        enc = NSShiftJISStringEncoding;
        break;
    }
    s = [[[NSString alloc] initWithBytes:bytes length:len
                                encoding:enc] autorelease];
    return s ? s : @"";
}

- (void)presentFrame
{
    const ogs2_fb *fb = ogs2_engine_frame(_engine);
    CGColorSpaceRef cs;
    CGContextRef ctx;
    CGImageRef img;
    int i, n = OGS2_LOGICAL_W * OGS2_LOGICAL_H;
    CGRect gr = [self gameRect];
    CGFloat scale = gr.size.width / OGS2_LOGICAL_W;
    for (i = 0; i < n; i++) {
        uint16_t px = fb->px[i];
        uint32_t r = (px >> 11) & 31, g = (px >> 5) & 63, b = px & 31;
        _rgba[i] = 0xFF000000u | ((r * 255 / 31) << 16) |
                   ((g * 255 / 63) << 8) | (b * 255 / 31);
    }
    cs = CGColorSpaceCreateDeviceRGB();
    ctx = CGBitmapContextCreate(_rgba, OGS2_LOGICAL_W, OGS2_LOGICAL_H, 8,
                                OGS2_LOGICAL_W * 4, cs,
                                kCGImageAlphaNoneSkipFirst |
                                kCGBitmapByteOrder32Little);
    img = CGBitmapContextCreateImage(ctx);
    [_imageView setFrame:gr];
    [_imageView setImage:[UIImage imageWithCGImage:img]];
    CGImageRelease(img);
    CGContextRelease(ctx);
    CGColorSpaceRelease(cs);

    /* 原生文字叠加（核心占位字形之上的可读层） */
    if (ogs2_engine_msg_active(_engine)) {
        size_t len;
        const uint8_t *text = ogs2_engine_msg_text(_engine, &len);
        NSString *full = [self decodeText:text length:len];
        NSUInteger shown = (NSUInteger)ogs2_engine_msg_shown(_engine);
        if (shown > [full length])
            shown = [full length];
        size_t nameLen;
        const uint8_t *name = ogs2_engine_msg_name(_engine, &nameLen);
        CGFloat textX = 210 * scale;
        [_msgLabel setText:[full substringToIndex:shown]];
        if (name) {
            [_nameLabel setText:[NSString stringWithFormat:@"\u3010%@\u3011",
                [self decodeText:name length:nameLen]]];
            [_nameLabel setFrame:CGRectMake(gr.origin.x + textX,
                                            gr.origin.y + 452 * scale,
                                            400 * scale, 24 * scale)];
            [_nameLabel setHidden:NO];
            [_msgLabel setFrame:CGRectMake(gr.origin.x + textX,
                                           gr.origin.y + 476 * scale,
                                           gr.size.width - textX - 20 * scale,
                                           100 * scale)];
        } else {
            [_nameLabel setHidden:YES];
            [_msgLabel setFrame:CGRectMake(gr.origin.x + textX,
                                           gr.origin.y + 456 * scale,
                                           gr.size.width - textX - 20 * scale,
                                           120 * scale)];
        }
        [_msgLabel setHidden:NO];
    } else {
        [_msgLabel setHidden:YES];
        [_nameLabel setHidden:YES];
    }
    [_statusLabel setFrame:CGRectInset(gr, 40, gr.size.height / 3)];
    if (ogs2_engine_done(_engine) ||
        strcmp(ogs2_engine_status(_engine), "running") != 0) {
        [_statusLabel setText:[NSString stringWithUTF8String:
                                   ogs2_engine_status(_engine)]];
        [_statusLabel setHidden:NO];
    } else {
        [_statusLabel setHidden:YES];
    }
    [self refreshChoices:gr scale:scale];
}

- (void)refreshChoices:(CGRect)gr scale:(CGFloat)scale
{
    uint32_t i, count = ogs2_engine_choice_count(_engine);
    while ([_choiceButtons count] > count) {
        [[_choiceButtons lastObject] removeFromSuperview];
        [_choiceButtons removeLastObject];
    }
    for (i = 0; i < count; i++) {
        UIButton *btn;
        int x, y, w, h;
        const uint8_t *text;
        size_t len;
        if (i < [_choiceButtons count]) {
            btn = [_choiceButtons objectAtIndex:i];
        } else {
            btn = [UIButton buttonWithType:UIButtonTypeRoundedRect];
            [btn addTarget:self action:@selector(onChoice:)
          forControlEvents:UIControlEventTouchUpInside];
            [[self view] addSubview:btn];
            [_choiceButtons addObject:btn];
        }
        [btn setTag:(NSInteger)i];
        ogs2_engine_choice_rect(_engine, i, &x, &y, &w, &h);
        [btn setFrame:CGRectMake(gr.origin.x + x * scale,
                                 gr.origin.y + y * scale,
                                 w * scale, h * scale)];
        if (ogs2_engine_choice_text(_engine, i, &text, &len) == OGS2_OK)
            [btn setTitle:[self decodeText:text length:len]
                 forState:UIControlStateNormal];
    }
}

- (void)frame:(CADisplayLink *)link
{
    CFTimeInterval now = CACurrentMediaTime();
    uint32_t dt = (uint32_t)((now - _lastTime) * 1000.0);
    (void)link;
    _lastTime = now;
    if (dt > 100)
        dt = 100;
    ogs2_engine_update(_engine, dt);
    [self presentFrame];
}

- (void)onTap:(UITapGestureRecognizer *)tap
{
    CGPoint p = [tap locationInView:[self view]];
    CGRect gr = [self gameRect];
    CGFloat scale = gr.size.width / OGS2_LOGICAL_W;
    if (_menuPanel && ![_menuPanel isHidden])
        return;
    if (p.x < 70 && p.y < 44)
        return; /* 菜单按钮区 */
    ogs2_engine_tap(_engine,
                    (int)((p.x - gr.origin.x) / scale),
                    (int)((p.y - gr.origin.y) / scale));
}

- (void)onChoice:(UIButton *)btn
{
    int x, y, w, h;
    ogs2_engine_choice_rect(_engine, (uint32_t)[btn tag], &x, &y, &w, &h);
    ogs2_engine_tap(_engine, x + w / 2, y + h / 2);
}

/* 小菜单：编码 / 文字速度 / 缩放 / 音量，点按循环切换 */
- (UIButton *)menuButton:(NSString *)title y:(CGFloat)y action:(SEL)action
{
    UIButton *btn = [UIButton buttonWithType:UIButtonTypeRoundedRect];
    [btn setTitle:title forState:UIControlStateNormal];
    [btn setFrame:CGRectMake(10, y, 220, 40)];
    [btn addTarget:self action:action
  forControlEvents:UIControlEventTouchUpInside];
    return btn;
}

- (void)refreshMenuTitles
{
    ogs2_settings *s = ogs2_engine_settings(_engine);
    NSArray *titles = [NSArray arrayWithObjects:
        [NSString stringWithFormat:@"编码: %@",
            s->encoding == OGS2_ENCODING_CP932 ? @"CP932" :
            s->encoding == OGS2_ENCODING_CP936 ? @"CP936" : @"UTF-8"],
        [NSString stringWithFormat:@"文字速度: %d ms/字", s->text_speed],
        [NSString stringWithFormat:@"缩放: %@",
            s->scale == OGS2_SCALE_INTEGER ? @"整数倍" : @"等比铺满"],
        [NSString stringWithFormat:@"音量: %d", s->volume],
        @"关闭", nil];
    NSUInteger i;
    for (i = 0; i < [titles count] && i < [[_menuPanel subviews] count]; i++)
        [[[_menuPanel subviews] objectAtIndex:i]
            setTitle:[titles objectAtIndex:i]
            forState:UIControlStateNormal];
}

- (void)toggleMenu
{
    if (!_menuPanel) {
        _menuPanel = [[UIView alloc] initWithFrame:CGRectMake(10, 44, 240, 240)];
        [_menuPanel setBackgroundColor:
            [UIColor colorWithWhite:0.1 alpha:0.9]];
        [_menuPanel addSubview:[self menuButton:@"" y:8
                                         action:@selector(menuEncoding)]];
        [_menuPanel addSubview:[self menuButton:@"" y:54
                                         action:@selector(menuSpeed)]];
        [_menuPanel addSubview:[self menuButton:@"" y:100
                                         action:@selector(menuScale)]];
        [_menuPanel addSubview:[self menuButton:@"" y:146
                                         action:@selector(menuVolume)]];
        [_menuPanel addSubview:[self menuButton:@"" y:192
                                         action:@selector(toggleMenu)]];
        [[self view] addSubview:_menuPanel];
    }
    [_menuPanel setHidden:![_menuPanel isHidden]];
    [self refreshMenuTitles];
}

- (void)menuEncoding
{
    ogs2_settings *s = ogs2_engine_settings(_engine);
    s->encoding = (ogs2_text_encoding)((s->encoding + 1) % 3);
    [self refreshMenuTitles];
}
- (void)menuSpeed
{
    ogs2_settings *s = ogs2_engine_settings(_engine);
    s->text_speed = s->text_speed == 0 ? 15 :
                    s->text_speed == 15 ? 30 :
                    s->text_speed == 30 ? 60 : 0;
    [self refreshMenuTitles];
}
- (void)menuScale
{
    ogs2_settings *s = ogs2_engine_settings(_engine);
    s->scale = s->scale == OGS2_SCALE_INTEGER ? OGS2_SCALE_FIT
                                              : OGS2_SCALE_INTEGER;
    [self refreshMenuTitles];
}
- (void)menuVolume
{
    ogs2_settings *s = ogs2_engine_settings(_engine);
    s->volume = (s->volume + 25) % 125;
    if (s->volume > 100)
        s->volume = 0;
    [self refreshMenuTitles];
}

- (BOOL)shouldAutorotate
{
    return YES;
}
- (NSUInteger)supportedInterfaceOrientations
{
    return UIInterfaceOrientationMaskLandscape;
}
- (BOOL)prefersStatusBarHidden
{
    return YES;
}

- (void)dealloc
{
    [_link invalidate];
    ogs2_engine_free(_engine);
    ogs2_atlas_free(&_atlas);
    free(_rgba);
    [_pakData release];
    [_choiceButtons release];
    [_imageView release];
    [_msgLabel release];
    [_nameLabel release];
    [_statusLabel release];
    [_menuPanel release];
    [super dealloc];
}
@end
