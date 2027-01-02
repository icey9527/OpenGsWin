#import "GameViewController.h"
#import <AVFoundation/AVFoundation.h>

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#import <AudioToolbox/AudioToolbox.h>
#include "ogs2_engine.h"
#include "ogs_launcher.h"
#include "ogs_gswin5.h"
#include "ogs_shell_cfg.h"

/* iOS 壳：手动内存管理，不用 ARC/AutoLayout/Swift。
   资源根（低->高优先）：bundle game/、Documents 根平铺 pak、
   Documents/game/。每根下子文件夹为一个游戏（game.ini 指定
   名/封面/引擎/入口/编码，见 docs/launcher.md）；旧平铺 pak
   探测为一项。只有一个游戏直接启动，多游戏显示启动列表。
   chs.pak 覆盖优先由核心保证；包外散文件走 ogs2_engine_set_file_cb
   兜底（选中游戏资源根内，高优先根先找）。pak 只载 root 本层
   （depth 0，防平铺根递归串入别的游戏的包）。诊断日志写
   Documents/opengswin.log（每启动截断重写）；单游戏启动失败/
   零游戏显示启动列表 + 中文原因 + 重新扫描。
   声音：AudioQueue 拉核心混音器 PCM。
   存档：单游戏/平铺 Documents/saves/data%02d.sav（原版名，旧
   slotN.sav 迁移读取）；多游戏各进 saves/<save_dir>/ 隔离。
   GsWin5：真接 core/gswin5 后端（99 opcode 事件接线）——资源根
   本层 DataPack5 全收，含入口脚本（ini entry，缺省 SysEntry，
   原版 FUN_00419082）最高优先者作脚本包、其余作资源包，
   update/tap/cancel/wheel/hover/音频/帧缓冲全走后端；存档
   序列化为原版容器 SAVE/data%03d.sav 落盘（带标记档完整
   恢复，原版 PC 档部分恢复，见 docs/gswin5.md）。_engine 在
   GsWin5 时只作壳层设置（缩放/编码/音量）载体，不推进。 */

#define OGS2_IOS_AUDIO_BUFFERS 3
#define OGS2_IOS_AUDIO_FRAMES 1024  /* 每 buffer 帧数，约 23ms */
#define OGS2_IOS_SAVE_SLOTS 4

/* 菜单/启动列表滚动：canCancelContentTouches=YES 还不够——
   UIScrollView 默认 touchesShouldCancelInContentView: 对
   UIControl 返回 NO，按钮几乎铺满面板，从按钮上起手滑动
   被按钮吞掉滚不动、只有边缘非按钮区能滚（真机反馈）。
   重写为一律 YES：拖动时滚动接管并发 TouchCancel 给按钮
   （点按 TouchUpInside 不误触、按住快进 TouchCancel 停、
   CG鉴赏长按靠偏移核对防误触）；静止点按/长按不受影响。 */
@interface OGSMenuScrollView : UIScrollView
@end
@implementation OGSMenuScrollView
- (BOOL)touchesShouldCancelInContentView:(UIView *)view
{
    (void)view;
    return YES;
}
@end

@interface GameViewController () <UIGestureRecognizerDelegate> {
    ogs2_engine *_engine;
    ogs_backend *_backend5;  /* GsWin5 后端（NULL=GsWin2 模式） */
    BOOL _gswin5Active;
    int _gswin5Scale;        /* GsWin5 无 System.sav，缩放跨启动保留 */
    ogs2_atlas _atlas;
    NSMutableArray *_pakData;   /* 持有 pak 字节，引擎只借指针 */
    NSString *_docsDir;
    NSString *_bundleGameDir;
    AudioQueueRef _audioQueue;
    UIImageView *_imageView;
    UILabel *_msgLabel;
    UILabel *_msg2Label;
    UILabel *_nameLabel;
    UILabel *_descLabel;
    NSData *_loadData;
    NSMutableArray *_looseData; /* 散文件字节持有（音频流借指针） */
    BOOL _ctrlHeld;
    UILabel *_statusLabel;
    NSString *_flashMessage;    /* 存/读档等一次性提示，盖过状态行数秒 */
    CFTimeInterval _flashUntil;
    UIView *_menuPanel;
    NSMutableArray *_menuButtons;
    NSMutableArray *_menuCmdButtons;
    UILabel *_menuTitleLabel;
    UIButton *_menuHoldBtn;
    UIButton *_menuListBtn;
    UIButton *_menuExitBtn;
    int _menuLang; /* 壳菜单语言 zh/ja/en，存 Documents/opengswin.cfg */
    ogs_shell_cfg _shellCfg; /* 六项壳设置（编码/速度/缩放/音量/
                                菜单语言；全屏恒开不存），同 cfg 全局 */
    BOOL _longPressCancel; /* 长按=取消/返回上级开关，cfg 持久化，默认开 */
    BOOL _encodingManual; /* cfg 有 encoding 键=用户手动改过，优先
                             于 chs 自动 CP936 与 game.ini 编码 */
    BOOL _hasChs;         /* 本游戏有 chs.pak（编码自动 CP936） */
    NSMutableArray *_saveSlotButtons;
    NSMutableArray *_loadSlotButtons;
    NSMutableArray *_choiceButtons;
    NSMutableArray *_choiceLabels;
    NSMutableArray *_backlogLabels;
    BOOL _started;
    int _lastEncoding;
    CADisplayLink *_link;
    CFTimeInterval _lastTime;
    double _dtCarryMs; /* dt 小数毫秒进位: 60Hz 16.667ms 截断成
                          16 会让全部动画系统性慢 ~4% */
    uint32_t *_rgba;
    uint32_t _lastGen;   /* 帧代次未变跳过整帧转换与贴屏 */
    CGSize _lastBounds;
    int _lastScale;    /* 缩放模式变化必须重贴（gen 不变也会变） */
    UIButton *_menuBtn;
    unsigned _frameCount;
    ogs_launcher_list *_games;
    UIView *_launcherView;
    UIScrollView *_launcherScroll;
    UILabel *_launcherStatus;
    NSMutableArray *_launcherCards;
    BOOL _launcherActive;
    BOOL _bootPending; /* 首帧后延后扫描+启动未跑（bootDeferred 守卫） */
    NSString *_launcherReason; /* 启动列表状态行（UI 建好前先存这里） */
    uint32_t _lastImageFailCount; /* 图片失败计数变化才写诊断日志 */
    NSString *_saveSubdir;    /* nil=旧平铺存档位置 */
    NSArray *_entryRoots;     /* 选中游戏资源根，低->高优先 */
    CGPoint _touchStart;
    CFTimeInterval _touchStartTime;
    BOOL _longPressed;
    int _maxTouches;
    NSTimer *_galleryHoldTimer; /* CG鉴赏长按计时（不用手势，见下） */
    BOOL _galleryHoldFired;
    CGFloat _galleryTouchOffsetY; /* 长按按下时菜单滚动偏移 */
}
- (void)startAudio;
- (void)stopAudio;
- (int)loadLooseFileKind:(ogs2_pak_kind)kind name:(const char *)name
                    data:(const uint8_t **)data size:(size_t *)size;
- (NSString *)savePathForSlot:(int)slot;
- (NSString *)legacySavePathForSlot:(int)slot;
- (NSData *)saveDataForSlot:(int)slot;
- (int)saveInfoForSlot:(int)slot info:(ogs2_save_info *)info;
- (int)saveLoadForSlot:(int)slot data:(const uint8_t **)data
                  size:(size_t *)size;
- (int)saveWriteForSlot:(int)slot data:(const uint8_t *)data
                   size:(size_t)size;
- (int)systemWriteData:(const uint8_t *)data size:(size_t)size;
- (int)msrfLoadData:(const uint8_t **)data size:(size_t *)size;
- (int)msrfWriteData:(const uint8_t *)data size:(size_t)size;
- (void)flashMessage:(NSString *)message;
- (void)scanGames;
- (void)bootDeferred;
- (int)pakMagicAtPath:(NSString *)path;
- (int)launchEntry:(const ogs_launcher_entry *)entry;
- (void)buildLauncherUI;
- (void)layoutLauncherCards;
- (NSString *)saveDirPath;
- (NSString *)systemSavPath;
- (void)setLauncherStatus:(NSString *)text;
- (NSString *)buildHash;
- (void)diagLog:(NSString *)line;
- (void)diagResetLog;
- (NSString *)kindName:(ogs2_pak_kind)kind;
- (NSString *)chineseEngineStatus;
- (NSString *)zeroGameReason;
- (void)rescanGames;
- (int)launchGsWin5:(const ogs_launcher_entry *)entry;
- (void)teardownBackend5;
- (NSString *)gswin5SaveDir;
- (void)gswin5WriteSysFiles;
- (void)gswin5LoadSysFiles;
- (int)gswin5SaveSlot:(int)slot isLoad:(int)isLoad;
- (void)renderAudio:(int16_t *)out frames:(size_t)frames;
- (void)hideMenuPanel;
- (void)clearCtrl;
- (void)returnToLauncher;
- (void)launchFailed:(const ogs_launcher_entry *)entry
              reason:(NSString *)reason;
- (BOOL)gamePoint:(CGPoint)p x:(int *)x y:(int *)y;
- (void)saveSystem;
- (void)toggleMenu;
@end

/* AudioQueue 回调（队列内部线程）：拉混音器 PCM 填满后重新入队。
   user 是 VC，按当前模式分发 GsWin2/GsWin5 混音器；模式切换与
   引擎释放前 stopAudio 先销毁队列，回调不会读到半切换状态。 */
static void audio_queue_cb(void *user, AudioQueueRef queue,
                           AudioQueueBufferRef buffer)
{
    size_t frames = buffer->mAudioDataBytesCapacity / (2 * sizeof(int16_t));
    [(GameViewController *)user renderAudio:(int16_t *)buffer->mAudioData
                                     frames:frames];
    buffer->mAudioDataByteSize = buffer->mAudioDataBytesCapacity;
    AudioQueueEnqueueBuffer(queue, buffer, 0, NULL);
}

/* 散文件回调：引擎复制字节，NSData autorelease 即可，
   指针在回调期间（当前 autorelease pool 内）有效。 */
static int loose_file_cb(void *user, ogs2_pak_kind kind, const char *name,
                         const uint8_t **data, size_t *size)
{
    return [(GameViewController *)user loadLooseFileKind:kind name:name
                                                    data:data size:size];
}

static int save_info_cb(void *user, int slot, ogs2_save_info *info)
{
    return [(GameViewController *)user saveInfoForSlot:slot info:info];
}

static int save_load_cb(void *user, int slot,
                        const uint8_t **data, size_t *size)
{
    return [(GameViewController *)user saveLoadForSlot:slot
                                                  data:data size:size];
}

static int save_write_cb(void *user, int slot,
                         const uint8_t *data, size_t size)
{
    return [(GameViewController *)user saveWriteForSlot:slot
                                                   data:data size:size];
}

static int system_write_cb(void *user, const uint8_t *data, size_t size)
{
    return [(GameViewController *)user systemWriteData:data size:size];
}

/* 已读分表 MSRF.DAT（原版 SAVE/MSRF.DAT）：Documents/SAVE/MSRF.DAT */
static int msrf_load_cb(void *user, const uint8_t **data, size_t *size)
{
    return [(GameViewController *)user msrfLoadData:data size:size];
}

static int msrf_write_cb(void *user, const uint8_t *data, size_t size)
{
    return [(GameViewController *)user msrfWriteData:data size:size];
}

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

- (NSString *)kindName:(ogs2_pak_kind)kind
{
    switch (kind) {
    case OGS2_PAK_SCR:   return @"SCR";
    case OGS2_PAK_GRP:   return @"GRP";
    case OGS2_PAK_BGM:   return @"BGM";
    case OGS2_PAK_SE:    return @"SE";
    case OGS2_PAK_VOICE: return @"VOICE";
    case OGS2_PAK_CHS:   return @"CHS";
    default:             return @"OTHER";
    }
}

/* build hash 由 build_ipa.sh 注入 Info.plist 的 OGSBuildHash
   （git short rev）；本地手编无此键时退回 CFBundleVersion。 */
- (NSString *)buildHash
{
    NSString *hash = [[NSBundle mainBundle]
        objectForInfoDictionaryKey:@"OGSBuildHash"];
    if ([hash isKindOfClass:[NSString class]] && [hash length] > 0)
        return hash;
    hash = [[NSBundle mainBundle]
        objectForInfoDictionaryKey:@"CFBundleVersion"];
    return [hash isKindOfClass:[NSString class]] && [hash length] > 0
        ? hash : @"dev";
}

/* 诊断日志：Documents/opengswin.log，每次启动截断重写（diagResetLog），
   之后追加。真机出问题时用户从文件共享取出这一份即可定位：
   build hash / 游戏条目 / roots / 每 pak 路径类别大小 / System.sav
   路径 / 图片失败名 / 启动与命令失败原因。 */
- (void)diagLog:(NSString *)line
{
    NSString *path;
    NSFileHandle *fh;
    if (!_docsDir || !line)
        return;
    NSLog(@"%@", line);
    path = [_docsDir stringByAppendingPathComponent:@"opengswin.log"];
    fh = [NSFileHandle fileHandleForWritingAtPath:path];
    if (!fh) {
        [[NSFileManager defaultManager] createFileAtPath:path
                                                contents:nil attributes:nil];
        fh = [NSFileHandle fileHandleForWritingAtPath:path];
    }
    if (!fh)
        return;
    [fh seekToEndOfFile];
    [fh writeData:[[NSString stringWithFormat:@"%@ %@\n",
                       [[NSDate date] description], line]
                      dataUsingEncoding:NSUTF8StringEncoding]];
    [fh closeFile];
}

- (void)diagResetLog
{
    NSString *path, *header;
    if (!_docsDir)
        return;
    path = [_docsDir stringByAppendingPathComponent:@"opengswin.log"];
    header = [NSString stringWithFormat:
        @"OpenGsWin 诊断日志\nbuild=%@ bundleVersion=%@ iOS=%@\n"
        @"Documents=%@\nbundleGame=%@\n",
        [self buildHash],
        [[NSBundle mainBundle]
            objectForInfoDictionaryKey:@"CFBundleVersion"],
        [[UIDevice currentDevice] systemVersion],
        _docsDir, _bundleGameDir];
    [header writeToFile:path atomically:YES
               encoding:NSUTF8StringEncoding error:NULL];
    NSLog(@"%@", header);
}

/* 核心 status 是英文短串，启动列表给用户看中文原因（原文进日志）。 */
- (NSString *)chineseEngineStatus
{
    const char *st = _engine ? ogs2_engine_status(_engine) : "";
    if (!st || !st[0] || strcmp(st, "running") == 0)
        return @"未知原因";
    if (strstr(st, "SCR pak not found"))
        return @"未找到 SCR 脚本包（游戏数据不完整，或 pak 放错目录）";
    if (strstr(st, "no game data"))
        return @"没有游戏数据";
    if (strstr(st, "vm error"))
        return @"脚本运行出错";
    if (strcmp(st, "ended") == 0)
        return @"游戏已结束";
    return [NSString stringWithUTF8String:st];
}

- (NSString *)zeroGameReason
{
    if (_games && _games->error_count > 0)
        return [NSString stringWithFormat:
            @"未找到可启动的游戏：%d 个 game.ini 解析失败（%s）。"
            @"修正后点「重新扫描」，详情见 Documents/opengswin.log",
            _games->error_count, _games->last_error];
    return @"未找到游戏：把每个游戏放进 Documents/game/<游戏名>/"
           @"（game.ini + pak），或把 pak 平铺放进 Documents/game/ "
           @"或 Documents/，然后点「重新扫描」";
}

/* 只读包头 28 字节（0x1C，GsWin2 包最小头长）判 magic：
   0=非 pak/太小/打不开，2=GsWin2 包，5=DataPack5。
   非 pak（散文件/存档/封面等）不做整文件映射——慢磁盘上
   mmap 建映射+首触页的代价只花在确认是 pak 的文件上，
   低内存下也不为无关文件占虚拟地址空间。 */
- (int)pakMagicAtPath:(NSString *)path
{
    NSFileHandle *fh = [NSFileHandle fileHandleForReadingAtPath:path];
    NSData *head;
    const void *bytes;
    if (!fh)
        return 0;
    head = [fh readDataOfLength:0x1C];
    [fh closeFile];
    if (!head || [head length] < 0x1C)
        return 0;
    bytes = [head bytes];
    if (memcmp(bytes, "DataPack5", 9) == 0)
        return 5;
    if (memcmp(bytes, "GswSys PACK 2.0", 15) == 0 ||
        memcmp(bytes, "OGS2 PACK 1.0", 13) == 0)
        return 2;
    return 0;
}

- (void)loadPaksFromDir:(NSString *)dir depth:(int)depth
{
    NSFileManager *fm = [NSFileManager defaultManager];
    NSArray *files = [[fm contentsOfDirectoryAtPath:dir error:NULL]
        sortedArrayUsingSelector:@selector(compare:)];
    NSString *file;
    for (file in files) {
        NSString *path = [dir stringByAppendingPathComponent:file];
        NSData *data;
        BOOL isDir = NO;
        if (![fm fileExistsAtPath:path isDirectory:&isDir])
            continue;
        if (isDir) {
            if (depth > 0)
                [self loadPaksFromDir:path depth:depth - 1];
            continue;
        }
        if ([[file lowercaseString] isEqualToString:@"font.atlas"]) {
            data = [NSData dataWithContentsOfFile:path];
            if (data) {
                ogs2_atlas tmp;
                memset(&tmp, 0, sizeof(tmp));
                BOOL atlasOk = ogs2_atlas_load([data bytes], [data length],
                                               &tmp) == OGS2_OK;
                [self diagLog:[NSString stringWithFormat:
                    @"font.atlas %@ size=%lu %@",
                    path, (unsigned long)[data length],
                    atlasOk ? @"OK" : @"加载失败"]];
                if (atlasOk) {
                    ogs2_atlas_free(&_atlas);
                    _atlas = tmp;
                }
            }
            continue;
        }
        {
            int magic = [self pakMagicAtPath:path];
            if (magic == 5) {
                [self diagLog:[NSString stringWithFormat:
                    @"pak %@ 是 DataPack5（GsWin5），GsWin2 启动忽略"
                    @"（混合引擎目录？）", path]];
                continue;
            }
            if (magic != 2)
                continue; /* 只认 PAK，散文件/存档不映射直接跳过 */
        }
        data = [NSData dataWithContentsOfMappedFile:path];
        if (!data || [data length] < 0x1C)
            continue;
        /* 读头与映射之间文件被换/截断的竞态：映射后复核 magic
           （首字节页本就要触，成本可忽略），不一致不喂引擎 */
        if (memcmp([data bytes], "GswSys PACK 2.0", 15) != 0 &&
            memcmp([data bytes], "OGS2 PACK 1.0", 13) != 0)
            continue;
        {
            ogs2_pak_kind kind = [self kindForName:file];
            BOOL ok = ogs2_engine_add_pak(_engine, kind, [data bytes],
                                          [data length]) == OGS2_OK;
            [self diagLog:[NSString stringWithFormat:
                @"pak %@ kind=%@ size=%lu %@",
                path, [self kindName:kind],
                (unsigned long)[data length], ok ? @"OK" : @"加载失败"]];
            if (ok) {
                [_pakData addObject:data];
                if (kind == OGS2_PAK_CHS)
                    _hasChs = YES;
            }
        }
    }
}

/* 包外散文件兜底：<game>/<类别>/<name>[.OGG|.ogg|.WAV|.wav]，
   Documents/game 优先于 bundle game（chs 覆盖由核心包查找保证）。 */
- (int)loadLooseFileKind:(ogs2_pak_kind)kind name:(const char *)name
                    data:(const uint8_t **)data size:(size_t *)size
{
    NSString *cat, *fileName;
    NSMutableArray *roots;
    NSArray *exts;
    NSUInteger r, e;
    if (!name || !name[0] || !data || !size)
        return 0;
    if (strchr(name, '/') || strchr(name, '\\'))
        return 0; /* 资源名本无分隔符，防路径穿越出 game 目录 */
    switch (kind) {
    case OGS2_PAK_SCR:   cat = @"SCR";   break;
    case OGS2_PAK_GRP:   cat = @"GRP";   break;
    case OGS2_PAK_BGM:   cat = @"BGM";   break;
    case OGS2_PAK_SE:    cat = @"SE";    break;
    case OGS2_PAK_VOICE: cat = @"VOICE"; break;
    case OGS2_PAK_CHS:   cat = @"CHS";   break;
    default:             cat = @"";      break; /* OTHER 在 game 根目录找 */
    }
    fileName = [NSString stringWithUTF8String:name];
    if (!fileName)
        return 0;
    roots = [NSMutableArray array];
    if (_entryRoots && [_entryRoots count] > 0) {
        NSInteger ri;
        for (ri = (NSInteger)[_entryRoots count] - 1; ri >= 0; ri--)
            [roots addObject:[_entryRoots objectAtIndex:(NSUInteger)ri]];
    } else {
        if (_docsDir)
            [roots addObject:[_docsDir stringByAppendingPathComponent:@"game"]];
        if (_bundleGameDir)
            [roots addObject:_bundleGameDir];
    }
    exts = [NSArray arrayWithObjects:@"", @".OGG", @".ogg",
                                     @".WAV", @".wav", nil];
    for (r = 0; r < [roots count]; r++) {
        NSString *dir = [roots objectAtIndex:r];
        if ([cat length] > 0)
            dir = [dir stringByAppendingPathComponent:cat];
        for (e = 0; e < [exts count]; e++) {
            NSString *path = [[dir stringByAppendingPathComponent:fileName]
                                 stringByAppendingString:
                                     [exts objectAtIndex:e]];
            NSData *fileData = [NSData dataWithContentsOfMappedFile:path];
            if (fileData && [fileData length] > 0) {
                [_looseData addObject:fileData];
                *data = [fileData bytes];
                *size = [fileData length];
                return 1;
            }
        }
    }
    return 0;
}

/* AudioQueue 输出：44100Hz 16-bit 立体声，3 个 buffer 轮转。
   随 view 生命周期启停（viewWillAppear/viewWillDisappear），
   stop 时直接销毁队列，下次 start 重建，避免停后 buffer 状态问题。 */
- (void)startAudio
{
    AudioStreamBasicDescription fmt;
    AudioQueueRef queue = NULL;
    OSStatus err;
    int i;
    if (_audioQueue || !_engine || _bootPending)
        return; /* 首帧/boot 前不起 AudioQueue 线程抢单核；
                   bootDeferred/launch 清 _bootPending 后再起 */
    memset(&fmt, 0, sizeof(fmt));
    fmt.mSampleRate = OGS2_AUDIO_RATE;
    fmt.mFormatID = kAudioFormatLinearPCM;
    fmt.mFormatFlags = kAudioFormatFlagIsSignedInteger |
                       kAudioFormatFlagIsPacked;
    fmt.mBytesPerPacket = (UInt32)(2 * sizeof(int16_t));
    fmt.mFramesPerPacket = 1;
    fmt.mBytesPerFrame = (UInt32)(2 * sizeof(int16_t));
    fmt.mChannelsPerFrame = 2;
    fmt.mBitsPerChannel = 16;
    /* runloop 传 NULL：回调在 AudioQueue 内部线程，不依赖主 runloop */
    err = AudioQueueNewOutput(&fmt, audio_queue_cb, self,
                              NULL, NULL, 0, &queue);
    if (err != noErr || !queue) {
        [self diagLog:[NSString stringWithFormat:
            @"AudioQueueNewOutput 失败 err=%d", (int)err]];
        return;
    }
    for (i = 0; i < OGS2_IOS_AUDIO_BUFFERS; i++) {
        AudioQueueBufferRef buffer = NULL;
        err = AudioQueueAllocateBuffer(
            queue, (UInt32)(OGS2_IOS_AUDIO_FRAMES * 2 * sizeof(int16_t)), &buffer);
        if (err != noErr || !buffer)
            break;
        audio_queue_cb(self, queue, buffer); /* 预填并入队 */
    }
    if (err == noErr)
        err = AudioQueueStart(queue, NULL);
    if (err != noErr) {
        [self diagLog:[NSString stringWithFormat:
            @"AudioQueue 启动失败 err=%d", (int)err]];
        AudioQueueDispose(queue, true);
        return;
    }
    _audioQueue = queue;
}

- (void)stopAudio
{
    if (!_audioQueue)
        return;
    AudioQueueStop(_audioQueue, true);
    AudioQueueDispose(_audioQueue, true);
    _audioQueue = NULL;
}

/* 存档目录：多游戏 saves/<save_dir>/，单游戏/平铺 saves/（旧位置） */
- (NSString *)saveDirPath
{
    NSString *dir = [_docsDir stringByAppendingPathComponent:@"saves"];
    if (_saveSubdir)
        dir = [dir stringByAppendingPathComponent:_saveSubdir];
    return dir;
}

- (NSString *)systemSavPath
{
    if (_saveSubdir)
        return [[self saveDirPath]
            stringByAppendingPathComponent:@"System.sav"];
    return [_docsDir stringByAppendingPathComponent:@"System.sav"];
}

/* 原版名 data%02d.sav（槽 0..199，快存 103）；写入一律此名 */
- (NSString *)savePathForSlot:(int)slot
{
    return [[self saveDirPath] stringByAppendingPathComponent:
        [NSString stringWithFormat:@"data%02d.sav", slot]];
}

/* 旧自定名 slotN.sav（N=槽+1），只迁移读取 */
- (NSString *)legacySavePathForSlot:(int)slot
{
    return [[self saveDirPath] stringByAppendingPathComponent:
        [NSString stringWithFormat:@"slot%d.sav", slot + 1]];
}

/* 读档顺序：本游戏 data%02d -> 本游戏旧名 -> 旧平铺位置两名
   （单游戏时代存档在加第二个游戏后仍可读，写入进本游戏目录） */
- (NSData *)saveDataForSlot:(int)slot
{
    NSData *d = [NSData dataWithContentsOfFile:[self savePathForSlot:slot]];
    if (!d)
        d = [NSData dataWithContentsOfFile:
                 [self legacySavePathForSlot:slot]];
    if (!d && _saveSubdir) {
        NSString *flat = [_docsDir stringByAppendingPathComponent:@"saves"];
        d = [NSData dataWithContentsOfFile:
            [flat stringByAppendingPathComponent:
                [NSString stringWithFormat:@"data%02d.sav", slot]]];
        if (!d)
            d = [NSData dataWithContentsOfFile:
                [flat stringByAppendingPathComponent:
                    [NSString stringWithFormat:@"slot%d.sav", slot + 1]]];
    }
    return d;
}

- (int)saveWriteForSlot:(int)slot data:(const uint8_t *)data
                   size:(size_t)size
{
    if (slot < 0 || slot >= 200 || !data)
        return 0;
    [[NSFileManager defaultManager] createDirectoryAtPath:[self saveDirPath]
                              withIntermediateDirectories:YES
                                               attributes:nil error:NULL];
    NSData *d = [NSData dataWithBytes:data length:size];
    return [d writeToFile:[self savePathForSlot:slot] atomically:YES];
}

/* TITLE_A 存档槽：100 槽与壳层小菜单前 4 槽共用同一批文件。
   章节/日期读存档结构体（不用 mtime）。 */
- (int)saveInfoForSlot:(int)slot info:(ogs2_save_info *)info
{
    NSData *d;
    if (!info || slot < 0 || slot >= 200) /* 含快存103 */
        return 0;
    memset(info, 0, sizeof(*info));
    info->chapter = -1;
    d = [self saveDataForSlot:slot];
    if (!d)
        return 1;
    info->exists = 1;
    ogs2_engine_save_info_parse([d bytes], [d length], info);
    return 1;
}

- (int)saveLoadForSlot:(int)slot data:(const uint8_t **)data
                  size:(size_t *)size
{
    if (slot < 0 || slot >= 200 || !data || !size)
        return 0;
    [_loadData release];
    _loadData = [[self saveDataForSlot:slot] retain];
    if (!_loadData || [_loadData length] == 0)
        return 0;
    *data = [_loadData bytes];
    *size = [_loadData length];
    return 1;
}

- (void)flashMessage:(NSString *)message
{
    /* 不释放 _loadData：save_load/msrf 回调借出的指针可能仍被
       核心持有，释放时机只在下次回调覆盖与 dealloc。 */
    [_flashMessage release];
    _flashMessage = [message retain];
    _flashUntil = CACurrentMediaTime() + 2.5;
}


/* ---- 启动列表：文件系统适配 / 扫描 / 按引擎启动 / 原生列表 UI ---- */
typedef struct { NSString *root; } ogs_fs_root;

static NSString *fs_path(ogs_fs_root *r, const char *rel)
{
    if (rel && rel[0])
        return [r->root stringByAppendingPathComponent:
                    [NSString stringWithUTF8String:rel]];
    return r->root;
}

static int ios_fs_list(void *user, const char *rel,
                       ogs_launcher_list_cb cb, void *cb_user)
{
    NSFileManager *fm = [NSFileManager defaultManager];
    NSString *dir = fs_path((ogs_fs_root *)user, rel);
    NSArray *files = [[fm contentsOfDirectoryAtPath:dir error:NULL]
        sortedArrayUsingSelector:@selector(compare:)];
    NSString *file;
    if (!files)
        return 0;
    for (file in files) {
        BOOL isDir = NO;
        [fm fileExistsAtPath:[dir stringByAppendingPathComponent:file]
                 isDirectory:&isDir];
        if (cb(cb_user, [file UTF8String], isDir ? 1 : 0))
            break;
    }
    return 1;
}

static int ios_fs_read(void *user, const char *rel,
                       uint8_t **out, size_t *size)
{
    NSData *d = [NSData dataWithContentsOfFile:
                    fs_path((ogs_fs_root *)user, rel)];
    if (!d)
        return 0;
    *size = [d length];
    *out = (uint8_t *)malloc(*size ? *size : 1);
    if (!*out)
        return 0;
    memcpy(*out, [d bytes], *size);
    return 1;
}

static int ios_fs_head(void *user, const char *rel, uint8_t *buf,
                       size_t cap, size_t *out)
{
    NSFileHandle *fh = [NSFileHandle fileHandleForReadingAtPath:
                           fs_path((ogs_fs_root *)user, rel)];
    NSData *d;
    if (!fh)
        return 0;
    d = [fh readDataOfLength:cap];
    [fh closeFile];
    *out = [d length];
    memcpy(buf, [d bytes], *out);
    return 1;
}

- (void)scanRoot:(NSString *)root
{
    ogs_fs_root r;
    ogs_launcher_fs fs;
    if (!root)
        return;
    r.root = root;
    fs.user = &r;
    fs.list_dir = ios_fs_list;
    fs.read_file = ios_fs_read;
    fs.read_head = ios_fs_head;
    ogs_launcher_scan(_games, &fs, [root UTF8String], NULL);
}

/* Documents 根直接放 pak 的旧形态：探测包头加 legacy 一项
   （扫描 Documents 本身会把 game/ 子目录误认成游戏，故单独处理）。 */
- (void)scanDocsRootLegacy
{
    NSFileManager *fm = [NSFileManager defaultManager];
    NSArray *files = [[fm contentsOfDirectoryAtPath:_docsDir error:NULL]
        sortedArrayUsingSelector:@selector(compare:)];
    NSString *file;
    const ogs_backend_ops *found = NULL;
    int mixed = 0;
    for (file in files) {
        NSString *path = [_docsDir stringByAppendingPathComponent:file];
        BOOL isDir = NO;
        NSFileHandle *fh;
        NSData *head;
        const ogs_backend_ops *ops;
        if (![fm fileExistsAtPath:path isDirectory:&isDir] || isDir)
            continue;
        fh = [NSFileHandle fileHandleForReadingAtPath:path];
        if (!fh)
            continue;
        head = [fh readDataOfLength:32];
        [fh closeFile];
        ops = ogs_backend_detect([head bytes], [head length]);
        if (!ops && [head length] >= 13 &&
            memcmp([head bytes], "OGS2 PACK 1.0", 13) == 0)
            ops = &ogs_gswin2_ops;
        if (ops) {
            if (!found)
                found = ops; /* 文件名序首个，确定性 */
            else if (ops->version != found->version)
                mixed = 1;
        }
    }
    if (found) {
        int idx = ogs_launcher_add_legacy(_games, [_docsDir UTF8String],
                                          found->version, NULL);
        if (mixed && idx >= 0) {
            _games->entries[idx].mixed_engine = 1;
            [self diagLog:@"Documents 根平铺混有两种引擎包，"
                          @"按文件名序首个引擎启动，另一引擎包忽略"];
        }
    }
}

- (void)scanGames
{
    int i;
    free(_games); /* 重新扫描时旧列表整块释放（条目无堆字段） */
    _games = (ogs_launcher_list *)calloc(1, sizeof(*_games));
    ogs_launcher_list_init(_games);
    [self scanRoot:_bundleGameDir];
    [self scanDocsRootLegacy];
    [self scanRoot:[_docsDir stringByAppendingPathComponent:@"game"]];
    ogs_launcher_finalize(_games);
    [self diagLog:[NSString stringWithFormat:
        @"扫描完成 count=%d visible=%d badIni=%d lastError=%s",
        _games->count, ogs_launcher_visible_count(_games),
        _games->error_count,
        _games->error_count ? _games->last_error : "-"]];
    for (i = 0; i < _games->count; i++) {
        const ogs_launcher_entry *e = &_games->entries[i];
        NSMutableString *roots = [NSMutableString string];
        int r;
        for (r = 0; r < e->root_count; r++)
            [roots appendFormat:@"%@%s", r ? @" | " : @"", e->roots[r]];
        [self diagLog:[NSString stringWithFormat:
            @"game[%d] id=%s name=%s engine=%d legacy=%d hidden=%d "
            @"mixed=%d entry=%s save_dir=%s roots=[%@]",
            i, e->id, e->name, (int)e->engine, e->legacy, e->hidden,
            e->mixed_engine,
            e->entry_script[0] ? e->entry_script : "(默认)",
            e->save_dir[0] ? e->save_dir : "(平铺)", roots]];
    }
}

static int ios_launch_gswin2(void *user, const ogs_launcher_entry *entry)
{
    return [(GameViewController *)user launchEntry:entry];
}

static int ios_launch_gswin5(void *user, const ogs_launcher_entry *entry)
{
    return [(GameViewController *)user launchGsWin5:entry];
}

/* GsWin5 存读回调：后端快照序列化为原版容器
   SAVE/data%03d.sav 落盘/读回（段布局见 docs/gswin5.md，
   原版 PC 档可部分恢复，带标记档完整恢复）。 */
static int gswin5_save_cb(void *user, int slot, int is_load)
{
    return [(GameViewController *)user gswin5SaveSlot:slot
                                               isLoad:is_load];
}

/* GsWin5 存档目录：与 MSRF 同规则（多游戏 saves/<dir>/SAVE，
   平铺 Documents/SAVE），与原版 PC 的 SAVE 文件夹对应。 */
- (NSString *)gswin5SaveDir
{
    NSString *dir = _saveSubdir
        ? [[self saveDirPath] stringByAppendingPathComponent:@"SAVE"]
        : [_docsDir stringByAppendingPathComponent:@"SAVE"];
    [[NSFileManager defaultManager] createDirectoryAtPath:dir
        withIntermediateDirectories:YES attributes:nil error:NULL];
    return dir;
}

- (void)gswin5WriteSysFiles
{
    static NSString *const names[3] = {
        @"SysFlag.dat", @"SysEnv.dat", @"SysMsgFlag.dat"
    };
    int i;
    if (!_gswin5Active || !_backend5 || !_docsDir)
        return;
    for (i = 0; i < 3; i++) {
        uint8_t *buf = NULL;
        size_t len = 0;
        ogs2_err err = i == 0
            ? ogs5_backend_sysflag_bytes(_backend5->impl, &buf, &len)
            : i == 1 ? ogs5_backend_sysenv_bytes(_backend5->impl,
                                                 &buf, &len)
                     : ogs5_backend_msgflag_bytes(_backend5->impl,
                                                  &buf, &len);
        if (err != OGS2_OK || !buf)
            continue;
        [[NSData dataWithBytes:buf length:len]
            writeToFile:[[self gswin5SaveDir]
                stringByAppendingPathComponent:names[i]]
             atomically:YES];
        free(buf);
    }
}

- (void)gswin5LoadSysFiles
{
    static NSString *const names[3] = {
        @"SysFlag.dat", @"SysEnv.dat", @"SysMsgFlag.dat"
    };
    int i;
    if (!_backend5 || !_docsDir)
        return;
    for (i = 0; i < 3; i++) {
        NSData *d = [NSData dataWithContentsOfFile:
            [[self gswin5SaveDir]
                stringByAppendingPathComponent:names[i]]];
        if (!d)
            continue;
        if (i == 0)
            ogs5_backend_sysflag_load(_backend5->impl, [d bytes],
                                      [d length]);
        else if (i == 1)
            ogs5_backend_sysenv_load(_backend5->impl, [d bytes],
                                     [d length]);
        else
            ogs5_backend_msgflag_load(_backend5->impl, [d bytes],
                                      [d length]);
    }
}

- (int)gswin5SaveSlot:(int)slot isLoad:(int)isLoad
{
    NSString *path;
    if (!_backend5 || !_docsDir || slot < 0 || slot >= 128)
        return 0;
    path = [[self gswin5SaveDir] stringByAppendingPathComponent:
        [NSString stringWithFormat:@"data%03d.sav", slot]];
    if (isLoad == 2) /* LOAD_RUN 探测槽位存在 */
        return [[NSFileManager defaultManager] fileExistsAtPath:path];
    if (!isLoad) {
        uint8_t *buf = NULL;
        size_t len = 0;
        BOOL ok;
        if (ogs5_backend_save_bytes(_backend5->impl, slot,
                                    &buf, &len) != OGS2_OK)
            return 0;
        ok = [[NSData dataWithBytes:buf length:len]
                 writeToFile:path atomically:YES];
        free(buf);
        [self gswin5WriteSysFiles];
        [self diagLog:[NSString stringWithFormat:
            @"GsWin5 存槽 %d %@ %@", slot, ok ? @"OK" : @"失败", path]];
        return ok;
    }
    {
        NSData *d = [NSData dataWithContentsOfFile:path];
        ogs2_err err;
        if (!d)
            return 0;
        err = ogs5_backend_load_bytes(_backend5->impl, slot,
                                      [d bytes], [d length]);
        [self diagLog:[NSString stringWithFormat:
            @"GsWin5 读槽 %d %@ %@", slot,
            err == OGS2_OK ? @"OK" : @"失败", path]];
        return err == OGS2_OK;
    }
}

- (void)clearCtrl
{
    if (_ctrlHeld) {
        _ctrlHeld = NO;
        if (_gswin5Active && _backend5)
            ogs5_backend_set_ctrl_skip(_backend5->impl, 0);
        if (_engine)
            ogs2_engine_set_ctrl_skip(_engine, 0);
    }
}

- (void)hideMenuPanel
{
    [self clearCtrl]; /* 面板藏起时按住快进必须松开，防粘连 */
    [_galleryHoldTimer invalidate]; /* 只停计时，不清已触发标志：
                                       长按成功关面板后松手仍须
                                       靠标志挡住补发的短按 */
    _galleryHoldTimer = nil;
    [_menuPanel setHidden:YES];
}

- (void)teardownBackend5
{
    if (_backend5) {
        ogs_backend_free(_backend5);
        _backend5 = NULL;
    }
    _gswin5Active = NO;
}

/* 启动失败统一回列表：列表可见、菜单钮/面板藏、Ctrl 松开。
   单游戏直启时列表 UI 可能还没建（_launcherView=nil，setHidden
   对 nil 安全），bootDeferred 随后按 _launcherActive 建。 */
- (void)launchFailed:(const ogs_launcher_entry *)entry
              reason:(NSString *)reason
{
    _started = NO;
    _launcherActive = YES;
    [_launcherView setHidden:NO];
    [_menuBtn setHidden:YES];
    [self hideMenuPanel];
    [self setLauncherStatus:[NSString stringWithFormat:
        @"%@ 启动失败：%@。补齐/修正文件后点「重新扫描」，"
        @"详情见 Documents/opengswin.log",
        [NSString stringWithUTF8String:entry->name], reason]];
    [self diagLog:[NSString stringWithFormat:
        @"启动失败 id=%s name=%s 原因=%@", entry->id, entry->name,
        reason]];
}

/* GsWin5 启动：资源根低->高、本层（depth 0 防串包）收全部
   DataPack5 + font.atlas，核心 attach_paks 选脚本包。失败
   回列表并说明，不冒充可玩。 */
- (int)launchGsWin5:(const ogs_launcher_entry *)entry
{
    int i;
    NSMutableArray *roots = [NSMutableArray array];
    NSMutableArray *pakDatas = [NSMutableArray array];
    NSMutableArray *pakPaths = [NSMutableArray array];
    const char *entryScript = entry->entry_script[0]
        ? entry->entry_script : "SysEntry";
    if (_started && !_gswin5Active)
        [self saveSystem]; /* 上一 GsWin2 游戏先落盘再拆 */
    if (_started && _gswin5Active)
        [self gswin5WriteSysFiles];
    [self stopAudio];
    [self teardownBackend5];
    ogs2_engine_free(_engine);
    _engine = ogs2_engine_new(); /* 只作壳层设置载体 */
    ogs2_engine_set_touch_mode(_engine, 1);
    [_pakData removeAllObjects];
    [_looseData removeAllObjects];
    ogs2_atlas_free(&_atlas);
    memset(&_atlas, 0, sizeof(_atlas));
    [_saveSubdir release];
    _saveSubdir = entry->save_dir[0]
        ? [[NSString stringWithUTF8String:entry->save_dir] retain] : nil;
    _lastImageFailCount = 0;
    _started = NO;
    for (i = 0; i < entry->root_count; i++)
        [roots addObject:[NSString stringWithUTF8String:entry->roots[i]]];
    [_entryRoots release];
    _entryRoots = [roots retain];
    [self diagLog:[NSString stringWithFormat:
        @"启动游戏 id=%s name=%s engine=GsWin5 entry=%s encoding=%s "
        @"save_dir=%s build=%@",
        entry->id, entry->name, entryScript,
        entry->has_encoding ? "ini 指定" : "默认 CP936",
        entry->save_dir[0] ? entry->save_dir : "(平铺)",
        [self buildHash]]];
    for (i = 0; i < entry->root_count; i++) {
        NSString *dir = [roots objectAtIndex:(NSUInteger)i];
        NSArray *files = [[[NSFileManager defaultManager]
            contentsOfDirectoryAtPath:dir error:NULL]
            sortedArrayUsingSelector:@selector(compare:)];
        NSString *file;
        [self diagLog:[NSString stringWithFormat:
            @"root[%d]（低->高优先）=%@", i, dir]];
        for (file in files) {
            NSString *path = [dir stringByAppendingPathComponent:file];
            BOOL isDir = NO;
            NSData *data;
            if (![[NSFileManager defaultManager]
                    fileExistsAtPath:path isDirectory:&isDir] || isDir)
                continue; /* depth 0：子文件夹是别的游戏，不串包 */
            if ([[file lowercaseString] isEqualToString:@"font.atlas"]) {
                data = [NSData dataWithContentsOfFile:path];
                if (data) {
                    ogs2_atlas tmp;
                    memset(&tmp, 0, sizeof(tmp));
                    if (ogs2_atlas_load([data bytes], [data length],
                                        &tmp) == OGS2_OK) {
                        ogs2_atlas_free(&_atlas);
                        _atlas = tmp;
                        [self diagLog:[NSString stringWithFormat:
                            @"font.atlas %@ OK", path]];
                    }
                }
                continue;
            }
            {
                int magic = [self pakMagicAtPath:path];
                if (magic == 0)
                    continue; /* 非 pak 不映射 */
                data = [NSData dataWithContentsOfMappedFile:path];
                if (!data || [data length] < 0x48)
                    continue;
                /* 映射后复核 magic（读头-映射竞态），不一致跳过 */
                if (magic == 5 &&
                    memcmp([data bytes], "DataPack5", 9) == 0) {
                    [pakDatas addObject:data];
                    [pakPaths addObject:path];
                    [self diagLog:[NSString stringWithFormat:
                        @"DataPack5 %@ size=%lu", path,
                        (unsigned long)[data length]]];
                } else if (magic == 2 &&
                           (memcmp([data bytes],
                                   "GswSys PACK 2.0", 15) == 0 ||
                            memcmp([data bytes],
                                   "OGS2 PACK 1.0", 13) == 0)) {
                    [self diagLog:[NSString stringWithFormat:
                        @"pak %@ 是 GsWin2 包，GsWin5 启动忽略"
                        @"（混合引擎目录？）", path]];
                }
            }
        }
    }
    _backend5 = ogs_backend_new(&ogs_gswin5_ops);
    if (!_backend5) {
        [self launchFailed:entry reason:@"GsWin5 后端创建失败"];
        [self startAudio];
        return 0;
    }
    {
        int n = (int)[pakDatas count], scriptIdx = -1;
        const uint8_t **datas = (const uint8_t **)malloc(
            sizeof(*datas) * (size_t)(n > 0 ? n : 1));
        size_t *sizes = (size_t *)malloc(
            sizeof(*sizes) * (size_t)(n > 0 ? n : 1));
        ogs2_err err;
        for (i = 0; i < n; i++) {
            datas[i] = [[pakDatas objectAtIndex:(NSUInteger)i] bytes];
            sizes[i] = [[pakDatas objectAtIndex:(NSUInteger)i] length];
        }
        err = ogs5_backend_attach_paks(_backend5->impl, datas, sizes, n,
                                       entryScript, &scriptIdx);
        free(datas);
        free(sizes);
        if (err != OGS2_OK) {
            [self teardownBackend5];
            [self launchFailed:entry reason:[NSString stringWithFormat:
                @"未找到含入口脚本 %s 的 DataPack5 脚本包"
                @"（共 %d 个 DataPack5，游戏数据不完整或入口名不对）",
                entryScript, n]];
            [self startAudio];
            return 0;
        }
        [self diagLog:[NSString stringWithFormat:
            @"GsWin5 脚本包=%@ 入口=%s 资源包=%d 个",
            [pakPaths objectAtIndex:(NSUInteger)scriptIdx],
            entryScript, n - 1]];
    }
    [_pakData addObjectsFromArray:pakDatas]; /* 后端借指针，持有 */
    _gswin5Active = YES;
    _started = YES;
    if (_atlas.data)
        ogs5_backend_set_atlas(_backend5->impl, &_atlas);
    /* 壳设置读回：手动编码 > ini > 默认 CP936；缩放/速度/音量
       取 cfg（GsWin5 无 System.sav，cfg 是唯一持久层） */
    ogs2_engine_settings(_engine)->encoding = _encodingManual
        ? (ogs2_text_encoding)_shellCfg.encoding
        : entry->has_encoding ? entry->encoding : OGS2_ENCODING_CP936;
    ogs2_engine_settings(_engine)->scale =
        (ogs2_scale_mode)_gswin5Scale;
    if (_shellCfg.text_speed_level >= 0) {
        ogs2_engine_settings(_engine)->text_speed_level =
            _shellCfg.text_speed_level;
        ogs2_engine_settings(_engine)->text_speed =
            _shellCfg.text_speed_level * 20;
    }
    if (_shellCfg.volume >= 0)
        ogs2_engine_settings(_engine)->volume = _shellCfg.volume;
    ogs5_backend_set_encoding(_backend5->impl,
        (int)ogs2_engine_settings(_engine)->encoding);
    ogs5_backend_set_volume(_backend5->impl,
        ogs2_engine_settings(_engine)->volume);
    ogs5_backend_set_save_cb(_backend5->impl, gswin5_save_cb, self);
    [self gswin5LoadSysFiles];
    _lastGen = 0;
    _launcherActive = NO;
    [_launcherView setHidden:YES];
    [_menuBtn setHidden:NO];
    [self hideMenuPanel];
    [_launcherReason release];
    _launcherReason = nil;
    [self diagLog:@"GsWin5 启动成功（存档 SAVE/data%03d.sav 落盘）"];
    [self startAudio];
    return 1;
}

/* GsWin2 启动：重建引擎，按资源根低->高优先加载 pak（旧合并顺序）。 */
- (int)launchEntry:(const ogs_launcher_entry *)entry
{
    int i;
    NSMutableArray *roots = [NSMutableArray array];
    if (_started && !_gswin5Active)
        [self saveSystem]; /* 上一游戏先落盘再拆 */
    if (_started && _gswin5Active)
        [self gswin5WriteSysFiles];
    [self stopAudio]; /* 引擎指针换新前先销毁队列，回调不悬空 */
    [self teardownBackend5];
    ogs2_engine_free(_engine);
    _engine = ogs2_engine_new();
    ogs2_engine_set_touch_mode(_engine, 1); /* 触屏适配：backlog 单指下滑/点空白退出等 */
    [_pakData removeAllObjects];
    [_looseData removeAllObjects];
    ogs2_atlas_free(&_atlas);
    memset(&_atlas, 0, sizeof(_atlas));
    [_saveSubdir release];
    _saveSubdir = entry->save_dir[0]
        ? [[NSString stringWithUTF8String:entry->save_dir] retain] : nil;
    _lastImageFailCount = 0;
    for (i = 0; i < entry->root_count; i++)
        [roots addObject:[NSString stringWithUTF8String:entry->roots[i]]];
    [_entryRoots release];
    _entryRoots = [roots retain];
    [self diagLog:[NSString stringWithFormat:
        @"启动游戏 id=%s name=%s engine=%d entry=%s encoding=%s "
        @"save_dir=%s build=%@",
        entry->id, entry->name, (int)entry->engine,
        entry->entry_script[0] ? entry->entry_script : "(默认 TITLE 等)",
        entry->has_encoding ? "ini 指定" : "System.sav/默认",
        entry->save_dir[0] ? entry->save_dir : "(平铺)",
        [self buildHash]]];
    for (i = 0; i < entry->root_count; i++)
        [self diagLog:[NSString stringWithFormat:
            @"root[%d]（低->高优先）=%@", i,
            [roots objectAtIndex:(NSUInteger)i]]];
    [self diagLog:[NSString stringWithFormat:@"System.sav=%@",
                       [self systemSavPath]]];
    /* depth 0：只载 root 本层 pak。平铺根（Documents 本身 /
       Documents/game）若递归一层，会把子文件夹里别的游戏的 pak
       一并载入串包（同名 SCR/GRP 互相覆盖）；游戏目录内 pak 本就
       平铺，散文件子目录走 loose file 回调，不靠这里递归。 */
    _hasChs = NO;
    for (i = 0; i < entry->root_count; i++)
        [self loadPaksFromDir:[roots objectAtIndex:(NSUInteger)i] depth:0];
    ogs2_engine_set_file_cb(_engine, loose_file_cb, self);
    ogs2_engine_set_save_cb(_engine, save_info_cb, save_load_cb, self);
    ogs2_engine_set_save_write_cb(_engine, save_write_cb);
    ogs2_engine_set_system_write_cb(_engine, system_write_cb);
    ogs2_engine_set_msrf_cb(_engine, msrf_load_cb, msrf_write_cb, self);
    if (_atlas.data)
        ogs2_engine_set_atlas(_engine, &_atlas);
    {
        NSData *sysData = [NSData dataWithContentsOfFile:
                              [self systemSavPath]];
        if (!sysData && _saveSubdir) /* 旧平铺 System.sav 迁移读取 */
            sysData = [NSData dataWithContentsOfFile:
                [_docsDir stringByAppendingPathComponent:@"System.sav"]];
        [self diagLog:[NSString stringWithFormat:
            @"System.sav %@ size=%lu",
            sysData ? @"存在" : @"不存在（首运行）",
            (unsigned long)[sysData length]]];
        if (sysData &&
            ogs2_engine_system_load(_engine, [sysData bytes],
                                    [sysData length]) != OGS2_OK)
            [self diagLog:@"System.sav 读取失败，保留原文件，"
                          @"用默认设置启动"];
    }
    if ([self systemEncoding] >= 0) /* 系统语言推断作默认 */
        ogs2_engine_settings(_engine)->encoding =
            (ogs2_text_encoding)[self systemEncoding];
    if (entry->has_encoding) /* ini 编码优先于 System.sav 旧设置 */
        ogs2_engine_settings(_engine)->encoding = entry->encoding;
    /* 壳设置读回（cfg 优先于 System.sav）：编码手动记录 >
       chs.pak 自动 CP936 > ini > 默认 CP932，与桌面三端一致；
       缩放/速度/音量取 cfg，缺键保留 System.sav/默认值 */
    if (_hasChs)
        ogs2_engine_settings(_engine)->encoding = OGS2_ENCODING_CP936;
    if (_encodingManual)
        ogs2_engine_settings(_engine)->encoding =
            (ogs2_text_encoding)_shellCfg.encoding;
    if (_shellCfg.scale >= 0)
        ogs2_engine_settings(_engine)->scale =
            (ogs2_scale_mode)_shellCfg.scale;
    if (_shellCfg.text_speed_level >= 0) {
        ogs2_engine_settings(_engine)->text_speed_level =
            _shellCfg.text_speed_level;
        ogs2_engine_settings(_engine)->text_speed =
            _shellCfg.text_speed_level * 20;
    }
    if (_shellCfg.volume >= 0)
        ogs2_engine_settings(_engine)->volume = _shellCfg.volume;
    if (entry->entry_script[0])
        _started = ogs2_engine_start_script(_engine,
                                            entry->entry_script) == OGS2_OK;
    else
        _started = ogs2_engine_start(_engine) == OGS2_OK;
    ogs2_engine_apply_volume(_engine);
    _lastGen = 0;
    if (_started) {
        _launcherActive = NO;
        [_launcherView setHidden:YES];
        [_menuBtn setHidden:NO];
        [self hideMenuPanel];
        [_launcherReason release];
        _launcherReason = nil;
        [self diagLog:[NSString stringWithFormat:
            @"启动成功 id=%s script=%s status=%s",
            entry->id, ogs2_engine_script_name(_engine),
            ogs2_engine_status(_engine)]];
    } else {
        [self launchFailed:entry reason:[self chineseEngineStatus]];
    }
    [self startAudio];
    return _started ? 1 : 0;
}

- (void)onLauncherCard:(UIButton *)btn
{
    ogs_launcher_launch_cb cb;
    const ogs_launcher_entry *entry;
    int idx = (int)[btn tag];
    if (!_games || idx < 0 || idx >= _games->count)
        return;
    entry = &_games->entries[idx];
    cb.user = self;
    cb.start_gswin2 = ios_launch_gswin2;
    cb.start_gswin5 = ios_launch_gswin5;
    if (ogs_launcher_launch(entry, &cb) < 0) {
        [self setLauncherStatus:[NSString stringWithFormat:
            @"%@ 启动失败：未识别出引擎（pak 包头探测失败），"
            @"请确认游戏文件完整，详情见 Documents/opengswin.log",
            [NSString stringWithUTF8String:entry->name]]];
        [self diagLog:[NSString stringWithFormat:
            @"启动失败 id=%s 原因=引擎未知", entry->id]];
    }
}

- (void)setLauncherStatus:(NSString *)text
{
    /* UI 可能还没建（单游戏直启失败）：先存 ivar，buildLauncherUI
       时填进状态行；已建好则直接刷新。 */
    [_launcherReason release];
    _launcherReason = [text retain];
    [_launcherStatus setText:text];
}

/* 重新扫描：用户经文件共享补/改游戏文件后不用杀进程。
   重扫后重建卡片；恰一个游戏直接试启动（失败留列表+中文原因），
   多个/零个留列表说明。 */
- (void)rescanGames
{
    int visible, i;
    if (_bootPending)
        return; /* boot 延后扫描还没跑，不与之竞态重复扫/建 UI */
    [self diagLog:@"重新扫描游戏"];
    [self hideMenuPanel];
    [self scanGames];
    if (_launcherView) {
        [_launcherView removeFromSuperview];
        [_launcherView release];
        _launcherView = nil;
        [_launcherCards release];
        _launcherCards = nil;
        [_launcherScroll release];
        _launcherScroll = nil;
        [_launcherStatus release];
        _launcherStatus = nil;
    }
    _launcherActive = YES;
    [_menuBtn setHidden:YES];
    [self buildLauncherUI];
    visible = ogs_launcher_visible_count(_games);
    if (visible == 1) {
        ogs_launcher_launch_cb cb;
        cb.user = self;
        cb.start_gswin2 = ios_launch_gswin2;
        cb.start_gswin5 = ios_launch_gswin5;
        for (i = 0; i < _games->count; i++)
            if (!_games->entries[i].hidden &&
                ogs_launcher_launch(&_games->entries[i], &cb) < 0)
                [self setLauncherStatus:[NSString stringWithFormat:
                    @"%@ 启动失败：未识别出引擎（pak 包头探测失败），"
                    @"详情见 Documents/opengswin.log",
                    [NSString stringWithUTF8String:
                        _games->entries[i].name]]];
    } else if (visible > 1) {
        [self setLauncherStatus:[NSString stringWithFormat:
            @"已重新扫描：发现 %d 个游戏，请点选启动", visible]];
    } else {
        [self setLauncherStatus:[self zeroGameReason]];
    }
    [self diagLog:[NSString stringWithFormat:
        @"重新扫描结果 visible=%d started=%d", visible, (int)_started]];
}

/* 折叠菜单「返回游戏列表」：当前游戏退出（GsWin2 先落
   System.sav，GsWin5 快照随进程内状态保留到下次启动拆毁），
   显示列表不自动重启动（单游戏也停在列表，可重新扫描/点选）。 */
- (void)returnToLauncher
{
    if (_bootPending)
        return; /* _games 未扫，buildLauncherUI 无数据可建 */
    if (_started && !_gswin5Active)
        [self saveSystem];
    if (_started && _gswin5Active)
        [self gswin5WriteSysFiles];
    [self stopAudio];
    [self hideMenuPanel];
    _started = NO;
    _launcherActive = YES;
    [_menuBtn setHidden:YES];
    if (!_launcherView)
        [self buildLauncherUI];
    [_launcherView setHidden:NO];
    [[self view] bringSubviewToFront:_launcherView];
    [self setLauncherStatus:[NSString stringWithFormat:
        @"已返回游戏列表（当前游戏已退出）：发现 %d 个游戏，请点选启动",
        ogs_launcher_visible_count(_games)]];
    [self diagLog:@"返回游戏列表"];
}

/* 原生列表：封面图（UIImage 可解 png/jpg/bmp）+ 游戏名 + 引擎/简介，
   点卡片启动。手动 frame，横屏锁定，bounds 变化时重排。 */
- (void)buildLauncherUI
{
    CGRect bounds = [[self view] bounds];
    UILabel *title;
    int i;
    if (!_games)
        return; /* boot 延后扫描未跑时无条目可建，防空解引用 */
    _launcherView = [[UIView alloc] initWithFrame:bounds];
    [_launcherView setBackgroundColor:
        [UIColor colorWithRed:0.07 green:0.07 blue:0.13 alpha:1]];
    [_launcherView setAutoresizingMask:
        UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight];
    title = [[UILabel alloc] initWithFrame:CGRectMake(24, 14, 480, 36)];
    [title setText:[NSString stringWithFormat:@"OpenGsWin  build %@",
                        [self buildHash]]];
    [title setTextColor:[UIColor colorWithRed:1 green:0.86 blue:0.31
                                        alpha:1]];
    [title setBackgroundColor:[UIColor clearColor]];
    [title setFont:[UIFont boldSystemFontOfSize:26]];
    [_launcherView addSubview:title];
    [title release];
    {
        UIButton *rescan = [UIButton buttonWithType:UIButtonTypeRoundedRect];
        [rescan setTitle:@"重新扫描" forState:UIControlStateNormal];
        [rescan setFrame:CGRectMake(bounds.size.width - 140, 14, 116, 36)];
        [rescan setAutoresizingMask:UIViewAutoresizingFlexibleLeftMargin];
        [rescan addTarget:self action:@selector(rescanGames)
            forControlEvents:UIControlEventTouchUpInside];
        [_launcherView addSubview:rescan];
    }
    _launcherStatus = [[UILabel alloc]
        initWithFrame:CGRectMake(24, 50, bounds.size.width - 48, 54)];
    [_launcherStatus setTextColor:
        [UIColor colorWithRed:1 green:0.63 blue:0.31 alpha:1]];
    [_launcherStatus setBackgroundColor:[UIColor clearColor]];
    [_launcherStatus setFont:[UIFont systemFontOfSize:15]];
    [_launcherStatus setNumberOfLines:3];
    [_launcherStatus setAutoresizingMask:UIViewAutoresizingFlexibleWidth];
    if (_launcherReason)
        [_launcherStatus setText:_launcherReason];
    [_launcherView addSubview:_launcherStatus];
    _launcherScroll = [[OGSMenuScrollView alloc]
        initWithFrame:CGRectMake(0, 110, bounds.size.width,
                                 bounds.size.height - 110)];
    [_launcherScroll setAutoresizingMask:
        UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight];
    [_launcherView addSubview:_launcherScroll];
    _launcherCards = [[NSMutableArray alloc] init];
    for (i = 0; i < _games->count; i++) {
        const ogs_launcher_entry *e = &_games->entries[i];
        UIButton *card;
        UILabel *name, *sub;
        if (e->hidden)
            continue;
        card = [UIButton buttonWithType:UIButtonTypeCustom];
        [card setTag:i];
        [card setBackgroundColor:
            [UIColor colorWithRed:0.14 green:0.14 blue:0.22 alpha:1]];
        [card addTarget:self action:@selector(onLauncherCard:)
            forControlEvents:UIControlEventTouchUpInside];
        if (e->cover[0]) {
            int r;
            for (r = e->root_count - 1; r >= 0; r--) {
                NSString *path = [[NSString stringWithUTF8String:
                                      e->roots[r]]
                    stringByAppendingPathComponent:
                        [NSString stringWithUTF8String:e->cover]];
                UIImage *img = [UIImage imageWithContentsOfFile:path];
                if (img) {
                    UIImageView *iv = [[UIImageView alloc]
                        initWithFrame:CGRectMake(2, 2, 172, 166)];
                    [iv setImage:img];
                    [iv setContentMode:UIViewContentModeScaleAspectFill];
                    [iv setClipsToBounds:YES];
                    [iv setUserInteractionEnabled:NO];
                    [card addSubview:iv];
                    [iv release];
                    break;
                }
            }
        }
        name = [[UILabel alloc] initWithFrame:CGRectMake(8, 172, 160, 24)];
        [name setText:[NSString stringWithUTF8String:e->name]];
        [name setTextColor:[UIColor whiteColor]];
        [name setBackgroundColor:[UIColor clearColor]];
        [name setFont:[UIFont boldSystemFontOfSize:16]];
        [card addSubview:name];
        [name release];
        sub = [[UILabel alloc] initWithFrame:CGRectMake(8, 198, 160, 20)];
        [sub setText:[NSString stringWithFormat:@"%@%@%@",
            e->engine == OGS_VERSION_GSWIN5 ? @"GsWin5" :
            e->engine == OGS_VERSION_GSWIN2 ? @"GsWin2" : @"?",
            e->description[0] ? @"  " : @"",
            [NSString stringWithUTF8String:e->description]]];
        [sub setTextColor:[UIColor colorWithWhite:0.67 alpha:1]];
        [sub setBackgroundColor:[UIColor clearColor]];
        [sub setFont:[UIFont systemFontOfSize:13]];
        [card addSubview:sub];
        [sub release];
        [_launcherScroll addSubview:card];
        [_launcherCards addObject:card];
    }
    [[self view] addSubview:_launcherView];
    [self layoutLauncherCards];
}

- (void)layoutLauncherCards
{
    CGFloat width = [[self view] bounds].size.width;
    int cols = (int)((width - 48 + 16) / (176 + 16));
    NSUInteger i;
    if (cols < 1)
        cols = 1;
    for (i = 0; i < [_launcherCards count]; i++) {
        int col = (int)i % cols, row = (int)i / cols;
        [[_launcherCards objectAtIndex:i]
            setFrame:CGRectMake(24 + col * (176 + 16),
                                8 + row * (224 + 16), 176, 224)];
    }
    [_launcherScroll setContentSize:CGSizeMake(
        width, 8 + (([_launcherCards count] + cols - 1) / cols) * 240)];
}

/* 首帧后延后启动（低内存/慢磁盘/单核）：viewDidLoad 只建黑
   画面+基础 UI，扫描游戏（bundle game/ -> Documents 根平铺 ->
   Documents/game/，低->高优先）与单游戏直启在此跑，磁盘 IO
   不堵首帧上屏。单游戏直接启动；启动失败/多游戏/零游戏显示
   启动列表 + 中文原因 + 重新扫描（不再黑屏只剩英文状态）。
   入口先清 _bootPending：重复 viewDidAppear/重复投递只跑
   一次，launch 内的 startAudio 也不再被 boot 门挡住。 */
- (void)bootDeferred
{
    int visible;
    if (!_bootPending)
        return;
    _bootPending = NO;
    [[NSFileManager defaultManager]
        createDirectoryAtPath:
            [_docsDir stringByAppendingPathComponent:@"game"]
        withIntermediateDirectories:YES attributes:nil error:NULL];
    [self diagResetLog];
    [self scanGames];
    visible = ogs_launcher_visible_count(_games);
    if (visible == 1) {
        int i;
        ogs_launcher_launch_cb cb;
        cb.user = self;
        cb.start_gswin2 = ios_launch_gswin2;
        cb.start_gswin5 = ios_launch_gswin5;
        for (i = 0; i < _games->count; i++)
            if (!_games->entries[i].hidden &&
                ogs_launcher_launch(&_games->entries[i], &cb) < 0)
                [self setLauncherStatus:[NSString stringWithFormat:
                    @"%@ 启动失败：未识别出引擎（pak 包头探测失败），"
                    @"请确认游戏文件完整，详情见 Documents/opengswin.log",
                    [NSString stringWithUTF8String:
                        _games->entries[i].name]]];
        if (!_started) {
            _launcherActive = YES; /* 单游戏启动失败也回列表 */
            if (!_launcherReason)
                [self setLauncherStatus:[NSString stringWithFormat:
                    @"启动失败：%@。详情见 Documents/opengswin.log",
                    [self chineseEngineStatus]]];
        }
    } else if (visible > 1) {
        _launcherActive = YES;
        [self setLauncherStatus:[NSString stringWithFormat:
            @"发现 %d 个游戏，请点选启动", visible]];
    } else {
        _launcherActive = YES;
        [self setLauncherStatus:[self zeroGameReason]];
        [self diagLog:@"零游戏：显示启动列表与放置说明"];
    }
    /* 按结果收尾 UI：列表态建/显 launcher、藏菜单钮与面板；
       进游戏态藏列表、显菜单钮并提到最前（launch 内已设过
       一遍，这里统一兜底，保证状态与显隐一致）。 */
    if (_launcherActive) {
        if (!_launcherView)
            [self buildLauncherUI];
        [_launcherView setHidden:NO];
        [[self view] bringSubviewToFront:_launcherView];
        [_menuBtn setHidden:YES];
        [self hideMenuPanel];
    } else {
        [_launcherView setHidden:YES];
        [_menuBtn setHidden:NO];
        [[self view] bringSubviewToFront:_menuBtn];
    }
    _lastTime = CACurrentMediaTime(); /* 扫描/启动耗时不算进首帧 dt */
    _dtCarryMs = 0;
    [self startAudio]; /* launch 已起则空转；列表态在此补起 */
}

- (void)viewDidLoad
{
    NSString *docs;
    UITapGestureRecognizer *tap;
    UIButton *menuBtn;
    [super viewDidLoad];
    [[AVAudioSession sharedInstance]
        setCategory:AVAudioSessionCategoryPlayback error:NULL];
    [[AVAudioSession sharedInstance] setActive:YES error:NULL];
    [[self view] setBackgroundColor:[UIColor blackColor]];
    _pakData = [[NSMutableArray alloc] init];
    _looseData = [[NSMutableArray alloc] init];
    _choiceButtons = [[NSMutableArray alloc] init];
    _choiceLabels = [[NSMutableArray alloc] init];
    _backlogLabels = [[NSMutableArray alloc] init];
    _menuButtons = [[NSMutableArray alloc] init];
    _menuCmdButtons = [[NSMutableArray alloc] init];
    _saveSlotButtons = [[NSMutableArray alloc] init];
    _loadSlotButtons = [[NSMutableArray alloc] init];
    _rgba = (uint32_t *)malloc(OGS2_LOGICAL_W * OGS2_LOGICAL_H * 4);
    _gswin5Scale = OGS2_SCALE_FIT;
    _engine = ogs2_engine_new();
    ogs2_engine_set_touch_mode(_engine, 1); /* 触屏适配：backlog 单指下滑/点空白退出等 */

    docs = [NSSearchPathForDirectoriesInDomains(NSDocumentDirectory,
                                                NSUserDomainMask, YES)
               objectAtIndex:0];
    _docsDir = [docs retain];
    [self loadShellCfg];
    _bundleGameDir = [[[[NSBundle mainBundle] resourcePath]
                          stringByAppendingPathComponent:@"game"] retain];
    /* 启动优化：viewDidLoad 只建黑画面+基础 UI 先上屏，扫描+启动
       延后到首帧后（viewDidAppear -> afterDelay:0 -> bootDeferred）。
       延后期间 _launcherActive=YES、_started=NO、菜单钮隐藏（见下）：
       frame/触摸/gamePoint 全走启动列表分支，不推进未启动的引擎、
       不误触；音频也等 boot 后再起（startAudio 的 _bootPending 门）。 */
    _bootPending = YES;
    _launcherActive = YES;
    _started = NO;

    _imageView = [[UIImageView alloc] initWithFrame:[[self view] bounds]];
    [_imageView setContentMode:UIViewContentModeScaleToFill];
    [_imageView setBackgroundColor:[UIColor blackColor]];
    [[self view] addSubview:_imageView];

    _msgLabel = [[UILabel alloc] initWithFrame:CGRectZero];
    [_msgLabel setTextColor:[UIColor whiteColor]];
    [_msgLabel setBackgroundColor:[UIColor clearColor]];
    [_msgLabel setNumberOfLines:0];
    [_msgLabel setLineBreakMode:NSLineBreakByCharWrapping];
    [_msgLabel setFont:[UIFont systemFontOfSize:20]];
    [[self view] addSubview:_msgLabel];

    _msg2Label = [[UILabel alloc] initWithFrame:CGRectZero];
    [_msg2Label setTextColor:[UIColor whiteColor]];
    [_msg2Label setBackgroundColor:[UIColor clearColor]];
    [_msg2Label setNumberOfLines:0];
    [_msg2Label setLineBreakMode:NSLineBreakByCharWrapping];
    [[self view] addSubview:_msg2Label];

    _descLabel = [[UILabel alloc] initWithFrame:CGRectZero];
    [_descLabel setTextColor:[UIColor colorWithRed:250/255.0
                                             green:250/255.0
                                              blue:250/255.0 alpha:1]];
    [_descLabel setBackgroundColor:[UIColor clearColor]];
    [_descLabel setNumberOfLines:1];
    [[self view] addSubview:_descLabel];

    _nameLabel = [[UILabel alloc] initWithFrame:CGRectZero];
    [_nameLabel setTextColor:[UIColor colorWithRed:0.94 green:0.90 blue:0.90 alpha:1]]; /* present 时按原版 MSG 颜色刷新 */
    [_nameLabel setBackgroundColor:[UIColor clearColor]];
    [_nameLabel setFont:[UIFont systemFontOfSize:20]];
    [[self view] addSubview:_nameLabel];

    _statusLabel = [[UILabel alloc] initWithFrame:CGRectZero];
    [_statusLabel setTextColor:[UIColor yellowColor]];
    [_statusLabel setBackgroundColor:[UIColor clearColor]];
    [_statusLabel setNumberOfLines:0];
    [_statusLabel setTextAlignment:NSTextAlignmentCenter];
    [[self view] addSubview:_statusLabel];

    menuBtn = [UIButton buttonWithType:UIButtonTypeCustom];
    [menuBtn setTitle:@"菜单" forState:UIControlStateNormal];
    [menuBtn setBackgroundColor:
        [UIColor colorWithRed:0.07 green:0.07 blue:0.11 alpha:0.85]];
    [menuBtn setTitleColor:[UIColor colorWithRed:0.91 green:0.86
                                             blue:0.75 alpha:1]
                  forState:UIControlStateNormal];
    [[menuBtn layer] setCornerRadius:6];
    [[menuBtn layer] setBorderWidth:1];
    [[menuBtn layer] setBorderColor:
        [[UIColor colorWithRed:0.59 green:0.50 blue:0.33 alpha:1]
            CGColor]];
    [[menuBtn titleLabel] setFont:[UIFont systemFontOfSize:15]];
    [menuBtn setFrame:CGRectMake(0, 0, 64, 36)];
    [menuBtn addTarget:self action:@selector(toggleMenu)
      forControlEvents:UIControlEventTouchUpInside];
    [[self view] addSubview:menuBtn];
    _menuBtn = menuBtn;
    /* boot 未完成：菜单钮先藏，launcher UI 等 bootDeferred
       扫描后按结果建（此时 _games 尚为 NULL，不能建列表） */
    [_menuBtn setHidden:YES];

    (void)tap; /* 点按走 touchesEnded 直达引擎，不被手势 requireFailure 拖住 */
    /* PC 操作触屏化：长按/双指点按=右键取消，上滑=滚轮上(回想)，
       下滑=滚轮下(推进)，顶部边缘下拉=原版顶部菜单（点条外/
       上滑隐藏）；backlog 内单指下滑到最新/点空白即退出
       （引擎 touch_mode），长按/双指退出保留 */
    UILongPressGestureRecognizer *lp =
        [[UILongPressGestureRecognizer alloc] initWithTarget:self
                                                      action:@selector(onCancel:)];
    [lp setMinimumPressDuration:0.45];
    [lp setCancelsTouchesInView:NO];
    [lp setDelegate:self]; /* 菜单面板内触摸不参与主画面手势竞争 */
    [[self view] addGestureRecognizer:lp];
    [lp release];
    UITapGestureRecognizer *twoTap =
        [[UITapGestureRecognizer alloc] initWithTarget:self
                                                action:@selector(onCancel:)];
    [twoTap setNumberOfTouchesRequired:2];
    [twoTap setCancelsTouchesInView:NO];
    [twoTap setDelegate:self];
    [[self view] addGestureRecognizer:twoTap];
    [twoTap release];
    /* 上/下滑在 touchesEnded 按位移判定滚轮 */

    /* iOS 后台/杀进程不走 viewWillDisappear/dealloc：System.sav 必须
       在 resign/background/terminate 时落盘，否则 G[100] 每次
       启动都是首运行（logo 后重走 OP、永远进不了主菜单；
       logo 本身每冷启动都播，读入清 G[70..79]）。 */
    [[NSNotificationCenter defaultCenter]
        addObserver:self selector:@selector(willResignActive)
               name:UIApplicationWillResignActiveNotification object:nil];
    [[NSNotificationCenter defaultCenter]
        addObserver:self selector:@selector(saveSystem)
               name:UIApplicationDidEnterBackgroundNotification object:nil];
    [[NSNotificationCenter defaultCenter]
        addObserver:self selector:@selector(saveSystem)
               name:UIApplicationWillTerminateNotification object:nil];
    [[NSNotificationCenter defaultCenter]
        addObserver:self selector:@selector(audioInterrupted:)
               name:AVAudioSessionInterruptionNotification object:nil];
    [[NSNotificationCenter defaultCenter]
        addObserver:self selector:@selector(restartAudio)
               name:UIApplicationDidBecomeActiveNotification object:nil];
    [[NSNotificationCenter defaultCenter]
        addObserver:self selector:@selector(audioRouteChanged:)
               name:AVAudioSessionRouteChangeNotification object:nil];
    [[_imageView layer] setMagnificationFilter:kCAFilterNearest];
    /* 缩小双线性防丢行（小屏横屏高<600），放大最近邻保锐度；
       CALayer 合成本就是 GPU，核心软件帧只上传纹理。 */
    [[_imageView layer] setMinificationFilter:kCAFilterLinear];
    _link = [CADisplayLink displayLinkWithTarget:self
                                        selector:@selector(frame:)];
    /* CommonModes：菜单/列表滚动（tracking mode）时帧回调不冻结 */
    [_link addToRunLoop:[NSRunLoop mainRunLoop]
                forMode:NSRunLoopCommonModes];
    _lastTime = CACurrentMediaTime();
    /* 音频不在此起：bootDeferred/launch 完成后再 startAudio，
       首帧前不起 AudioQueue 线程（startAudio 亦有 _bootPending 门） */
}

- (void)renderAudio:(int16_t *)out frames:(size_t)frames
{
    if (_gswin5Active && _backend5)
        ogs5_backend_audio_render(_backend5->impl, out, frames);
    else if (_engine && ogs2_engine_audio(_engine))
        ogs2_audio_render(ogs2_engine_audio(_engine), out, frames);
    else
        memset(out, 0, frames * 2 * sizeof(int16_t));
}
- (void)restartAudio
{
    [[AVAudioSession sharedInstance] setActive:YES error:NULL];
    [self stopAudio];
    [self startAudio];
}
- (void)audioInterrupted:(NSNotification *)note
{
    NSNumber *type = [[note userInfo]
        objectForKey:AVAudioSessionInterruptionTypeKey];
    if ([type unsignedIntegerValue] ==
        AVAudioSessionInterruptionTypeBegan) {
        [self stopAudio]; /* 中断期停队列，防恢复后队列僵死无声 */
        [self diagLog:@"音频中断开始，停 AudioQueue"];
    } else if ([type unsignedIntegerValue] ==
               AVAudioSessionInterruptionTypeEnded) {
        [self diagLog:@"音频中断结束，重建 AudioQueue"];
        [self restartAudio];
    }
}
- (void)audioRouteChanged:(NSNotification *)note
{
    NSNumber *reason = [[note userInfo]
        objectForKey:AVAudioSessionRouteChangeReasonKey];
    /* 拔耳机等旧设备消失：重建队列切到新路由（扬声器） */
    if ([reason unsignedIntegerValue] ==
        AVAudioSessionRouteChangeReasonOldDeviceUnavailable)
        [self restartAudio];
}
- (void)willResignActive
{
    [self clearCtrl]; /* 按住快进不粘连到回前台 */
    _longPressed = NO;
    _maxTouches = 0;
    [self saveSystem];
}
- (void)viewWillAppear:(BOOL)animated
{
    [super viewWillAppear:animated];
    [self startAudio]; /* boot 前被 _bootPending 门挡，boot 后补起 */
}

- (void)viewDidAppear:(BOOL)animated
{
    [super viewDidAppear:animated];
    /* 首帧（黑画面）已上屏后再投递扫描+启动：afterDelay:0 让出
       一次 runloop 提交，磁盘 IO 不堵首帧。重复 appear 会重复
       投递，bootDeferred 入口清 _bootPending 保证只跑一次。 */
    if (_bootPending)
        [self performSelector:@selector(bootDeferred) withObject:nil
                   afterDelay:0];
}

- (int)systemWriteData:(const uint8_t *)data size:(size_t)size
{
    if (!_docsDir)
        return 0;
    [[NSFileManager defaultManager] createDirectoryAtPath:[self saveDirPath]
                              withIntermediateDirectories:YES
                                               attributes:nil error:NULL];
    NSData *d = [NSData dataWithBytes:data length:size];
    BOOL ok = [d writeToFile:[self systemSavPath] atomically:YES];
    /* 原版设置画面改速度/音量走此回调，同步刷新 cfg，
       防 cfg 旧值重启时盖掉原版设置的新值 */
    if (ok && _started && !_gswin5Active)
        [self saveShellCfg];
    return ok;
}

- (NSString *)msrfPath
{
    NSString *dir = _saveSubdir
        ? [[self saveDirPath] stringByAppendingPathComponent:@"SAVE"]
        : [_docsDir stringByAppendingPathComponent:@"SAVE"];
    [[NSFileManager defaultManager] createDirectoryAtPath:dir
        withIntermediateDirectories:YES attributes:nil error:NULL];
    return [dir stringByAppendingPathComponent:@"MSRF.DAT"];
}

- (int)msrfLoadData:(const uint8_t **)data size:(size_t *)size
{
    NSData *d;
    if (!_docsDir)
        return 0;
    d = [NSData dataWithContentsOfFile:[self msrfPath]];
    if (!d)
        return 0;
    [_loadData release];
    _loadData = [d retain];
    *data = [_loadData bytes];
    *size = [_loadData length];
    return 1;
}

- (int)msrfWriteData:(const uint8_t *)data size:(size_t)size
{
    NSData *d;
    if (!_docsDir)
        return 0;
    d = [NSData dataWithBytes:data length:size];
    return [d writeToFile:[self msrfPath] atomically:YES];
}

- (void)saveSystem
{
    size_t size = 0;
    if (!_engine || !_docsDir || !_started)
        return; /* 启动失败不写默认档 */
    if (_gswin5Active) {
        [self gswin5WriteSysFiles]; /* SysFlag/SysEnv/SysMsgFlag */
        [self saveShellCfg];
        return;
    }
    ogs2_engine_msrf_flush(_engine); /* 已读分表同步落盘 */
    if (ogs2_engine_system_save(_engine, NULL, 0, &size) != OGS2_OK)
        return;
    NSMutableData *data = [NSMutableData dataWithLength:size];
    if (ogs2_engine_system_save(_engine, [data mutableBytes], size,
                                &size) == OGS2_OK) {
        [[NSFileManager defaultManager]
            createDirectoryAtPath:[self saveDirPath]
            withIntermediateDirectories:YES attributes:nil error:NULL];
        if (![data writeToFile:[self systemSavPath] atomically:YES])
            [self diagLog:[NSString stringWithFormat:
                @"System.sav 写入失败 path=%@", [self systemSavPath]]];
    }
    [self saveShellCfg]; /* cfg 与 System.sav 同步（后台/退出时） */
}

- (void)viewWillDisappear:(BOOL)animated
{
    [self saveSystem];
    [self stopAudio];
    [super viewWillDisappear:animated];
}

- (CGRect)gameRect
{
    CGRect bounds = [[self view] bounds];
    /* 刘海/灵动岛/Home 条安全区：画面与命中同源避开（iOS 11+，
       旧系统无 safeAreaInsets 退回全屏）。横屏刘海在侧边，
       不避会把窗口按钮/对话框边压在刘海下点不到。 */
    if ([[self view] respondsToSelector:@selector(safeAreaInsets)]) {
        UIEdgeInsets insets = [[self view] safeAreaInsets];
        bounds.origin.x += insets.left;
        bounds.origin.y += insets.top;
        bounds.size.width -= insets.left + insets.right;
        bounds.size.height -= insets.top + insets.bottom;
        if (bounds.size.width < 1 || bounds.size.height < 1)
            bounds = [[self view] bounds];
    }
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
    return CGRectMake(bounds.origin.x +
                          (bounds.size.width - OGS2_LOGICAL_W * scale) / 2,
                      bounds.origin.y +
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
    if (!s)
        return @"";
    /* yami 汉化包：GBK 无 ♪(U+266A)，scw.py 封包映射为占位符
       ∮(GBK A1D3 / U+222E)，原版 exe 靠 TextOutW hook 还原；
       本壳解码后同映射。≪/≫ 封包已直接映射《/》(A1B6/A1B7)，
       CP936 可正常显示，无需处理。 */
    if (ogs2_engine_settings(_engine)->encoding == OGS2_ENCODING_CP936)
        s = [s stringByReplacingOccurrencesOfString:@"∮"
                                         withString:@"♪"];
    return s;
}

/* 剥 #F/#B/#N/#D/#S/#M/#W 控制码（核心 shown 只计显示字符，与此对齐） */
- (NSString *)cleanText:(NSString *)text
{
    NSMutableString *m = [NSMutableString stringWithString:text];
    const char *codes = "FBN DSMW";
    int i;
    for (i = 0; codes[i]; i++) {
        if (codes[i] == ' ')
            continue;
        [m replaceOccurrencesOfString:
            [NSString stringWithFormat:@"#%c", codes[i]] withString:@""
                              options:0 range:NSMakeRange(0, [m length])];
    }
    return m;
}

/* 按原版步进手动断行：每行 21 全角（42 半角单位），不靠 UILabel
   比例字体 wrapping（换行点会与核心分叉）。 */
- (NSString *)wrapText:(NSString *)text
{
    NSMutableString *out = [NSMutableString string];
    int units = 0;
    NSUInteger i, n = [text length];
    for (i = 0; i < n; i++) {
        unichar c = [text characterAtIndex:i];
        int w;
        if (c == '\n') {
            [out appendString:@"\n"];
            units = 0;
            continue;
        }
        w = (c >= 0x1100 && c != 0x2014) ? 2 : 1;
        /* 禁则：、。・！？」』】）］｝等不落行首，挂在本行末 */
        if (units + w > 42 &&
            ![@"、。・！？」』】）］｝，．：；…‥ーぁぃぅぇぉっゃゅょゎァィゥェォッャュョヮ"
                containsString:[NSString stringWithFormat:@"%C", c]]) {
            [out appendString:@"\n"];
            units = 0;
        }
        [out appendFormat:@"%C", c];
        units += w;
    }
    return out;
}
- (int)lineCount:(NSString *)text
{
    int lines = 1;
    NSUInteger i;
    for (i = 0; i < [text length]; i++)
        if ([text characterAtIndex:i] == '\n')
            lines++;
    return lines;
}

/* UILabel 行高锁原版 26*scale（默认行高约1.19em 会把坐标撑开） */
- (void)setLabel:(UILabel *)label text:(NSString *)text
        fontSize:(CGFloat)fontSize lineHeight:(CGFloat)lineHeight
{
    NSMutableParagraphStyle *style =
        [[[NSMutableParagraphStyle alloc] init] autorelease];
    NSDictionary *attrs;
    [style setMinimumLineHeight:lineHeight];
    [style setMaximumLineHeight:lineHeight];
    [style setLineBreakMode:NSLineBreakByCharWrapping];
    attrs = [NSDictionary dictionaryWithObjectsAndKeys:
        [UIFont systemFontOfSize:fontSize], NSFontAttributeName,
        style, NSParagraphStyleAttributeName, nil];
    [label setAttributedText:
        [[[NSAttributedString alloc] initWithString:text
                                         attributes:attrs] autorelease]];
}

- (void)presentFrame
{
    /* 绘制与命中同一 gameRect（见 gamePoint:）；帧源按模式选 */
    const ogs2_fb *fb = (_gswin5Active && _backend5)
        ? _backend5->ops->frame(_backend5->impl)
        : ogs2_engine_frame(_engine);
    uint32_t gen = (_gswin5Active && _backend5)
        ? _backend5->ops->frame_gen(_backend5->impl)
        : ogs2_engine_frame_gen(_engine);
    CGSize bounds = [[self view] bounds].size;
    if (_flashMessage && CACurrentMediaTime() >= _flashUntil) {
        [_flashMessage release]; _flashMessage = nil;
        [_statusLabel setHidden:YES]; /* 过期立即藏，防静止帧早退永盖屏 */
    }
    if (gen == _lastGen && gen != 0 &&
        CGSizeEqualToSize(bounds, _lastBounds) && !_flashMessage &&
        (int)ogs2_engine_settings(_engine)->encoding == _lastEncoding &&
        (int)ogs2_engine_settings(_engine)->scale == _lastScale)
        return; /* 静止画面：零转换、零贴屏 */
    _lastGen = gen;
    _lastBounds = bounds;
    _lastScale = (int)ogs2_engine_settings(_engine)->scale;
    _lastEncoding = (int)ogs2_engine_settings(_engine)->encoding;
    [[self view] bringSubviewToFront:_menuBtn];
    if (_menuPanel && ![_menuPanel isHidden])
        [[self view] bringSubviewToFront:_menuPanel];
    if (_flashMessage) /* 命令失败提示盖过折叠菜单面板，确保看得见 */
        [[self view] bringSubviewToFront:_statusLabel];
    CGColorSpaceRef cs;
    CGContextRef ctx;
    CGImageRef img;
    int i, n = OGS2_LOGICAL_W * OGS2_LOGICAL_H;
    CGRect gr = [self gameRect];
    CGFloat scale = gr.size.width / OGS2_LOGICAL_W;
    for (i = 0; i < n; i++) {
        uint16_t px = fb->px[i];
        uint32_t r = (px >> 11) & 31, g = (px >> 5) & 63, b = px & 31;
        _rgba[i] = 0xFF000000u | (((r << 3) | (r >> 2)) << 16) |
                   (((g << 2) | (g >> 4)) << 8) | ((b << 3) | (b >> 2));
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

    if (_gswin5Active && _backend5) {
        ogs5_backend_state st;
        UILabel *l;
        ogs5_backend_get_state(_backend5->impl, &st);
        [_msg2Label setHidden:YES];
        [_nameLabel setHidden:YES];
        [_descLabel setHidden:YES];
        for (l in _choiceLabels) [l setHidden:YES];
        for (l in _backlogLabels) [l setHidden:YES];
        /* 无字形图集时后端正文是占位方块：原生叠 MSG 原文
           （全文显示，不跟逐字进度）；有图集后端已画字不双写 */
        if (!_atlas.data && st.wait_kind == OGS5_WAIT_MSG &&
            st.msg_text[0]) {
            NSString *full = [self cleanText:
                [self decodeText:(const uint8_t *)st.msg_text
                          length:strlen(st.msg_text)]];
            [self setLabel:_msgLabel text:[self wrapText:full]
                  fontSize:20 * scale lineHeight:26 * scale];
            [_msgLabel setTextColor:[UIColor whiteColor]];
            [_msgLabel setFrame:CGRectMake(gr.origin.x + 52 * scale,
                                           gr.origin.y + 448 * scale,
                                           696 * scale, 130 * scale)];
            [_msgLabel setHidden:NO];
        } else {
            [_msgLabel setHidden:YES];
        }
        /* GsWin5 选择肢/回想叠字（此前只有 MSG，选择肢在
           iOS 上无字）：几何与后端底板一致（选择板 128..671
           bh36 间隔8 居中；回想每页5条 y=56+k*102）。
           悬停底板 SYSSELWND2 白板，文字深色。 */
        if (!_atlas.data && st.wait_kind == OGS5_WAIT_SEL) {
            int count = 0, bh = 36, y0, i;
            char text[512];
            while (ogs5_backend_sel_text(_backend5->impl, count,
                                         text, sizeof(text)))
                count++;
            y0 = (600 - count * (bh + 8)) / 2;
            while ((int)[_choiceLabels count] < count) {
                UILabel *nl = [[UILabel alloc]
                    initWithFrame:CGRectZero];
                [nl setBackgroundColor:[UIColor clearColor]];
                [nl setTextAlignment:NSTextAlignmentCenter];
                [[self view] addSubview:nl];
                [_choiceLabels addObject:nl];
                [nl release];
            }
            for (i = 0; i < count; i++) {
                UILabel *cl = [_choiceLabels objectAtIndex:i];
                if (!ogs5_backend_sel_text(_backend5->impl, i,
                                           text, sizeof(text))) {
                    [cl setHidden:YES]; continue;
                }
                [cl setFont:[UIFont systemFontOfSize:
                    OGS2_MSG_FONT_PX * scale]];
                [cl setTextColor:i == st.sel_hover
                    ? [UIColor colorWithRed:32/255.0 green:32/255.0
                                       blue:64/255.0 alpha:1]
                    : [UIColor whiteColor]];
                [cl setShadowColor:i == st.sel_hover
                    ? [UIColor clearColor]
                    : [UIColor colorWithWhite:0.12 alpha:1]];
                [cl setShadowOffset:CGSizeMake(2 * scale, 2 * scale)];
                [cl setTransform:CGAffineTransformIdentity];
                [cl setAlpha:1];
                [cl setText:[self cleanText:[self decodeText:
                    (const uint8_t *)text length:strlen(text)]]];
                [cl setFrame:CGRectMake(
                    gr.origin.x + 128 * scale,
                    gr.origin.y + (y0 + i * (bh + 8) +
                        (bh - OGS2_MSG_FONT_PX) / 2) * scale,
                    543 * scale, OGS2_MSG_FONT_PX * scale)];
                [cl setHidden:NO];
            }
        }
        if (!_atlas.data && st.backlog_active) {
            int i;
            while ([_backlogLabels count] < 5) {
                UILabel *nl = [[UILabel alloc]
                    initWithFrame:CGRectZero];
                [nl setBackgroundColor:[UIColor clearColor]];
                [nl setNumberOfLines:0];
                [[self view] addSubview:nl];
                [_backlogLabels addObject:nl];
                [nl release];
            }
            for (i = 0; i < 5; i++) {
                UILabel *bl = [_backlogLabels objectAtIndex:i];
                char text[512];
                if (!ogs5_backend_backlog_entry(_backend5->impl, i,
                                                text, sizeof(text),
                                                NULL, 0)) {
                    [bl setHidden:YES]; continue;
                }
                [bl setFont:[UIFont systemFontOfSize:
                    OGS2_MSG_FONT_PX * scale]];
                [bl setTextColor:[UIColor whiteColor]];
                [bl setText:[self wrapText:[self cleanText:
                    [self decodeText:(const uint8_t *)text
                              length:strlen(text)]]]];
                [bl setFrame:CGRectMake(gr.origin.x + 52 * scale,
                                        gr.origin.y +
                                            (56 + i * 102) * scale,
                                        696 * scale, 96 * scale)];
                [bl setHidden:NO];
            }
        }
        [_statusLabel setFrame:CGRectInset(gr, 40, gr.size.height / 3)];
        if (_flashMessage && CACurrentMediaTime() < _flashUntil) {
            [_statusLabel setText:_flashMessage];
            [_statusLabel setHidden:NO];
        } else if (st.done || !_started) {
            [_statusLabel setText:@"游戏已结束（菜单可返回游戏列表）"];
            [_statusLabel setHidden:NO];
        } else {
            [_statusLabel setHidden:YES];
        }
        return;
    }

    /* 原生文字叠加（核心占位字形之上的可读层） */
    if (ogs2_engine_msg_visible(_engine) && !_atlas.data) { /* 有图集核心已画字，UILabel 不双写 */
        size_t len;
        const uint8_t *text = ogs2_engine_msg_text(_engine, &len);
        NSString *full = [self cleanText:[self decodeText:text length:len]];
        NSUInteger shown = (NSUInteger)ogs2_engine_msg_shown1(_engine);
        NSUInteger pageStart =
            (NSUInteger)ogs2_engine_msg_page_start(_engine);
        if (shown > [full length])
            shown = [full length];
        if (pageStart > shown)
            pageStart = shown;
        size_t nameLen;
        const uint8_t *name = ogs2_engine_msg_name(_engine, &nameLen);
        /* 原版几何：x=210(EV 150)、名字 y=456、正文 y=482、第二流
           y=508、18pt=24px、行高26、每行21全角；只按 scale 缩放。 */
        CGFloat textX = ogs2_engine_msg_text_x(_engine) * scale;
        CGFloat fontPx = OGS2_MSG_FONT_PX * scale;
        [_msgLabel setFont:[UIFont systemFontOfSize:fontPx]];
        [_nameLabel setFont:[UIFont systemFontOfSize:fontPx]];
        /* config 字节9 阴影开关 */
        BOOL shadow = ogs2_engine_settings(_engine)->text_shadow;
        [_msgLabel setShadowColor:shadow
            ? [UIColor colorWithWhite:0.12 alpha:1] : nil];
        [_msgLabel setShadowOffset:CGSizeMake(2 * scale, 2 * scale)];
        [_nameLabel setShadowColor:shadow
            ? [UIColor colorWithWhite:0.12 alpha:1] : nil];
        [_nameLabel setShadowOffset:CGSizeMake(2 * scale, 2 * scale)];
        uint32_t argb = ogs2_engine_msg_color(_engine);
        /* 确认框压暗保留 96/256，正文同步灰显（原版对比图） */
        /* 确认框保留 96/256；backlog 整帧压暗一半（原版 alpha128
           自混合），壳层当前正文同步灰显，条目保持亮色 */
        CGFloat dimK = ogs2_engine_confirm_active(_engine)
            ? (96.0 / 256.0)
            : (ogs2_engine_backlog_active(_engine) ? 0.5 : 1.0);
        UIColor *msgColor = [UIColor colorWithRed:((argb >> 16) & 255) / 255.0 * dimK
                                            green:((argb >> 8) & 255) / 255.0 * dimK
                                             blue:(argb & 255) / 255.0 * dimK alpha:1];
        [_msgLabel setTextColor:msgColor];
        [_nameLabel setTextColor:msgColor];
        /* 分页：只显示当前页（pageStart..shown），清屏继续 */
        NSString *wrapped = [self wrapText:
            [full substringWithRange:NSMakeRange(pageStart,
                                                 shown - pageStart)]];
        int msgLines = [self lineCount:wrapped];
        [self setLabel:_msgLabel text:wrapped
              fontSize:fontPx lineHeight:OGS2_MSG_LINE_H * scale];
        {
            size_t len2;
            const uint8_t *text2 = ogs2_engine_msg_text2(_engine, &len2);
            if (text2) {
                NSString *full2 = [self cleanText:
                    [self decodeText:text2 length:len2]];
                NSUInteger shown2 =
                    (NSUInteger)ogs2_engine_msg_shown2(_engine);
                uint32_t argb2 = ogs2_engine_msg_color2(_engine);
                if (shown2 > [full2 length])
                    shown2 = [full2 length];
                [_msg2Label setTextColor:
                    [UIColor colorWithRed:((argb2 >> 16) & 255) / 255.0 * dimK
                                    green:((argb2 >> 8) & 255) / 255.0 * dimK
                                     blue:(argb2 & 255) / 255.0 * dimK alpha:1]];
                [_msg2Label setShadowColor:shadow
                    ? [UIColor colorWithWhite:0.12 alpha:1] : nil];
                [_msg2Label setShadowOffset:
                    CGSizeMake(2 * scale, 2 * scale)];
                NSString *wrapped2 = [self wrapText:
                    [full2 substringToIndex:shown2]];
                [self setLabel:_msg2Label text:wrapped2
                      fontSize:fontPx
                    lineHeight:OGS2_MSG_LINE_H * scale];
                /* frame 高=实际行数：UILabel 垂直居中，固定高会让
                   单行下沉、逐行上跳（坐标 bug 主因） */
                [_msg2Label setFrame:CGRectMake(
                    gr.origin.x + textX, gr.origin.y + (508 - 6) * scale, /* UILabel 居中墨迹下沉约6px，上移对齐原版 */
                    (OGS2_MSG_COLS * OGS2_MSG_FONT_PX + 4) * scale,
                    [self lineCount:wrapped2] * OGS2_MSG_LINE_H * scale)];
                [_msg2Label setHidden:NO];
            } else {
                [_msg2Label setHidden:YES];
            }
        }
        if (name) {
            [self setLabel:_nameLabel
                      text:[NSString stringWithFormat:@"\u3010%@\u3011",
                            [self decodeText:name length:nameLen]]
                  fontSize:fontPx lineHeight:OGS2_MSG_LINE_H * scale];
            [_nameLabel setFrame:CGRectMake(gr.origin.x + textX,
                                            gr.origin.y + (OGS2_MSG_TEXT_Y - 6) * scale,
                                            OGS2_MSG_COLS * OGS2_MSG_FONT_PX * scale,
                                            OGS2_MSG_LINE_H * scale)];
            [_nameLabel setHidden:NO];
            [_msgLabel setFrame:CGRectMake(gr.origin.x + textX,
                                           gr.origin.y + (OGS2_MSG_TEXT_Y + OGS2_MSG_LINE_H - 6) * scale,
                                           (OGS2_MSG_COLS * OGS2_MSG_FONT_PX + 4) * scale,
                                           (msgLines > 3 ? 3 : msgLines) * OGS2_MSG_LINE_H * scale)];
        } else {
            [_nameLabel setHidden:YES];
            [_msgLabel setFrame:CGRectMake(gr.origin.x + textX,
                                           gr.origin.y + (OGS2_MSG_TEXT_Y - 6) * scale,
                                           (OGS2_MSG_COLS * OGS2_MSG_FONT_PX + 4) * scale,
                                           (msgLines > 4 ? 4 : msgLines) * OGS2_MSG_LINE_H * scale)];
        }
        [_msgLabel setHidden:NO];
    } else {
        [_msgLabel setHidden:YES];
        [_msg2Label setHidden:YES];
        [_nameLabel setHidden:YES];
    }
    /* MENU_BTN 悬停说明文（无字形图集时原生叠加；有图集核心已画） */
    {
        size_t descLen = 0;
        const uint8_t *desc = ogs2_engine_menu_desc(_engine, &descLen);
        if (desc && !_atlas.data) {
            [_descLabel setFont:
                [UIFont systemFontOfSize:OGS2_MSG_FONT_PX * scale]];
            [_descLabel setText:[self cleanText:
                [self decodeText:desc length:descLen]]];
            int descX = 235, descY = 500;
            ogs2_engine_menu_desc_pos(_engine, &descX, &descY);
            [_descLabel setFrame:CGRectMake(gr.origin.x + descX * scale,
                                            gr.origin.y + descY * scale,
                                            410 * scale, OGS2_MSG_LINE_H * scale)];
            [_descLabel setHidden:NO];
        } else {
            [_descLabel setHidden:YES];
        }
    }
    [_statusLabel setFrame:CGRectInset(gr, 40, gr.size.height / 3)];
    if (_flashMessage && CACurrentMediaTime() < _flashUntil) {
        [_statusLabel setText:_flashMessage];
        [_statusLabel setHidden:NO];
    } else if (ogs2_engine_done(_engine) || !_started) {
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
    /* 选择肢底图/光晕核心绘制；无字形图集时壳层叠文字标签，
       否则只有底图没有字（真机 bug）。点按走 onTap 进引擎命中。 */
    uint32_t i, count = ogs2_engine_choice_count(_engine);
    while ([_choiceLabels count] < count) {
        UILabel *l = [[UILabel alloc] initWithFrame:CGRectZero];
        [l setBackgroundColor:[UIColor clearColor]];
        [l setTextAlignment:NSTextAlignmentCenter];
        [[self view] addSubview:l];
        [_choiceLabels addObject:l];
        [l release];
    }
    for (i = 0; i < [_choiceLabels count]; i++) {
        UILabel *l = [_choiceLabels objectAtIndex:i];
        if (i >= count || _atlas.data) { [l setHidden:YES]; continue; }
        int x, y, w, h; const uint8_t *text; size_t len;
        ogs2_engine_choice_rect(_engine, i, &x, &y, &w, &h);
        if (ogs2_engine_choice_text(_engine, i, &text, &len) != OGS2_OK) {
            [l setHidden:YES]; continue;
        }
        [l setFont:[UIFont systemFontOfSize:OGS2_MSG_FONT_PX * scale]];
        { uint32_t col = ogs2_engine_choice_color(_engine, i);
          [l setTextColor:[UIColor colorWithRed:((col >> 16) & 255) / 255.0
                                          green:((col >> 8) & 255) / 255.0
                                           blue:(col & 255) / 255.0
                                          alpha:1]]; }
        [l setShadowColor:[UIColor colorWithWhite:0.12 alpha:1]];
        [l setShadowOffset:CGSizeMake(2 * scale, 2 * scale)];
        [l setText:[self cleanText:[self decodeText:text length:len]]];
        [l setAlpha:ogs2_engine_choice_factor(_engine, i) / 256.0 *
            (ogs2_engine_backlog_active(_engine) ? 0.5 : 1.0)];
        [l setFrame:CGRectMake(gr.origin.x + x * scale,
                               gr.origin.y + (y + (h - OGS2_MSG_FONT_PX) / 2) * scale,
                               w * scale, OGS2_MSG_FONT_PX * scale)];
        /* 文字与底图同 factor 缩放（原版表面缩放） */
        {
            CGFloat f = ogs2_engine_choice_factor(_engine, i) / 256.0;
            if (f < 0.01) f = 0.01;
            [l setTransform:CGAffineTransformMakeScale(f, f)];
        }
        [l setHidden:NO];
    }
    /* backlog 文字（无图集时叠标签，每页 3 条） */
    while ([_backlogLabels count] < 3) {
        UILabel *l = [[UILabel alloc] initWithFrame:CGRectZero];
        [l setBackgroundColor:[UIColor clearColor]];
        [l setNumberOfLines:0];
        [[self view] addSubview:l];
        [_backlogLabels addObject:l];
        [l release];
    }
    for (i = 0; i < 3; i++) {
        UILabel *l = [_backlogLabels objectAtIndex:i];
        const uint8_t *text; size_t len;
        if (_atlas.data ||
            !ogs2_engine_backlog_entry(_engine, (int)i, &text, &len)) {
            [l setHidden:YES]; continue;
        }
        {
            int bx, by, bw, bh;
            ogs2_engine_backlog_rect(_engine, (int)i, &bx, &by, &bw, &bh);
            [l setFont:[UIFont systemFontOfSize:OGS2_MSG_FONT_PX * scale]];
            /* 悬停色 0xffff6262，常色白（原版 FUN_0040d500） */
            [l setTextColor:(int)i == ogs2_engine_backlog_hover(_engine)
                ? [UIColor colorWithRed:1 green:98/255.0 blue:98/255.0
                                  alpha:1]
                : [UIColor whiteColor]];
            [l setText:[self wrapText:[self cleanText:
                [self decodeText:text length:len]]]];
            [l setFrame:CGRectMake(gr.origin.x + bx * scale,
                                   gr.origin.y + by * scale,
                                   bw * scale, bh * scale)];
        }
        [l setHidden:NO];
    }
}

- (void)frame:(CADisplayLink *)link
{
    CFTimeInterval now = CACurrentMediaTime();
    double elapsedMs = (now - _lastTime) * 1000.0 + _dtCarryMs;
    uint32_t dt;
    (void)link;
    _lastTime = now;
    if (_bootPending)
        return; /* 黑画面首帧期：不推进未启动引擎、不贴帧；
                   _lastTime 已刷新，boot 后 dt 不跳变 */
    if (elapsedMs > 100.0) {
        dt = 100;
        _dtCarryMs = 0; /* 后台恢复不额外追赶 */
    } else {
        dt = (uint32_t)elapsedMs;
        _dtCarryMs = elapsedMs - dt;
    }
    if (_launcherActive) {
        if (!CGRectEqualToRect([_launcherView frame],
                               [[self view] bounds])) {
            [_launcherView setFrame:[[self view] bounds]];
            [self layoutLauncherCards];
        }
        return;
    }
    /* 顶部菜单弹出时藏折叠按钮，免遮 SAVE 左端 */
    [_menuBtn setHidden:!_gswin5Active && _engine &&
                        ogs2_engine_top_menu_active(_engine)];
    if (_ctrlHeld && (!_menuPanel || [_menuPanel isHidden]))
        [self clearCtrl]; /* 不变式：面板藏起按住快进必松开 */
    if (!_menuPanel || [_menuPanel isHidden] || _ctrlHeld) {
        /* 菜单暂停；按住快进时照常推进（GsWin5 无快进，面板开即停） */
        if (_gswin5Active && _backend5) {
            if (!_menuPanel || [_menuPanel isHidden])
                _backend5->ops->update(_backend5->impl, dt);
        } else {
            ogs2_engine_update(_engine, dt);
        }
    }
    if (!_gswin5Active) { /* 图片失败名进诊断日志（计数变化才写） */
        uint32_t failCount = ogs2_engine_image_fail_count(_engine);
        if (failCount != _lastImageFailCount) {
            _lastImageFailCount = failCount;
            [self diagLog:[NSString stringWithFormat:
                @"图片加载失败 count=%u name=%s script=%s",
                failCount, ogs2_engine_image_fail_name(_engine),
                ogs2_engine_script_name(_engine)]];
        }
    }
    _frameCount++;
    if (_frameCount == 120 || _frameCount % 600 == 0)
        [self saveSystem]; /* G[100] 等尽早落盘防重走首运行；logo 本就每冷启动重播 */
    [self presentFrame];
}

/* 触摸坐标单源：绘制（presentFrame 的 gameRect）与命中
   （tap/cancel/wheel/hover/press）共用此换算。letterbox 黑边
   与壳菜单按钮区不进引擎；边缘点钳到 799/599 不越界。 */
- (BOOL)gamePoint:(CGPoint)p x:(int *)x y:(int *)y
{
    CGRect gr = [self gameRect];
    CGFloat scale;
    int gx, gy;
    if (_launcherActive ||
        (![_menuBtn isHidden] &&
         CGRectContainsPoint([_menuBtn frame], p)) ||
        !CGRectContainsPoint(gr, p))
        return NO;
    scale = gr.size.width / OGS2_LOGICAL_W;
    if (scale <= 0)
        return NO;
    gx = (int)((p.x - gr.origin.x) / scale);
    gy = (int)((p.y - gr.origin.y) / scale);
    if (gx < 0) gx = 0;
    if (gy < 0) gy = 0;
    if (gx >= OGS2_LOGICAL_W) gx = OGS2_LOGICAL_W - 1;
    if (gy >= OGS2_LOGICAL_H) gy = OGS2_LOGICAL_H - 1;
    *x = gx;
    *y = gy;
    return YES;
}

- (void)dispatchTapX:(int)x y:(int)y
{
    if (_gswin5Active && _backend5)
        _backend5->ops->tap(_backend5->impl, x, y);
    else
        ogs2_engine_tap(_engine, x, y);
}

- (void)onTap:(UITapGestureRecognizer *)tap
{
    CGPoint p = [tap locationInView:[self view]];
    int x, y;
    if (_menuPanel && ![_menuPanel isHidden]) {
        if (!CGRectContainsPoint([_menuPanel frame], p) &&
            !CGRectContainsPoint([_menuBtn frame], p))
            [self hideMenuPanel]; /* 点面板外关菜单，不进引擎 */
        return;
    }
    if ([self gamePoint:p x:&x y:&y])
        [self dispatchTapX:x y:y];
}

- (void)onCancel:(UIGestureRecognizer *)g
{
    CGPoint p;
    int x, y;
    if (_launcherActive) return;
    if (_menuPanel && ![_menuPanel isHidden]) return;
    if ([g isKindOfClass:[UILongPressGestureRecognizer class]]) {
        if ([g state] != UIGestureRecognizerStateBegan) return;
        if ([g numberOfTouches] != 1) return; /* 双指走 twoTap */
        _longPressed = YES; /* 松手不补点按 */
        /* 开关关：长按不再取消/返回上级；backlog 内长按条目
           回跳是专用长按，保留（核心 cancel 点条目回跳） */
        if (!_longPressCancel &&
            !(_engine && ogs2_engine_backlog_active(_engine)))
            return;
    }
    p = [g locationInView:[self view]];
    if (![self gamePoint:p x:&x y:&y])
        return; /* 菜单按钮/黑边长按不取消游戏 */
    if (_gswin5Active && _backend5)
        _backend5->ops->cancel(_backend5->impl, x, y);
    else
        ogs2_engine_cancel(_engine, x, y);
}
- (void)onSwipe:(int)dir
{
    int x, y;
    if (_menuPanel && ![_menuPanel isHidden]) return;
    if (![self gamePoint:_touchStart x:&x y:&y]) return;
    if (_gswin5Active && _backend5)
        _backend5->ops->wheel(_backend5->impl, dir, x, y);
    else
        ogs2_engine_wheel(_engine, dir, x, y);
}
/* 触摸按下/移动即 hover（菜单说明文/chip 悬停态），抬起判定点选 */
- (void)hoverAt:(CGPoint)p
{
    int x, y;
    if ((_menuPanel && ![_menuPanel isHidden]) ||
        ![self gamePoint:p x:&x y:&y])
        return; /* 折叠面板打开时触摸不穿透引擎 hover/press */
    if (_gswin5Active && _backend5)
        _backend5->ops->hover(_backend5->impl, x, y);
    else
        ogs2_engine_hover(_engine, x, y);
}
/* 仍有手指按着（Began/Moved/Stationary）时不结算手势：
   双指取消时先抬的一指若结算并清 _maxTouches，后抬的一指
   会误补一次点按（手势互相撤销的根源）。 */
- (BOOL)hasActiveTouches:(UIEvent *)event
{
    UITouch *t;
    for (t in [event allTouches]) {
        UITouchPhase ph = [t phase];
        if (ph == UITouchPhaseBegan || ph == UITouchPhaseMoved ||
            ph == UITouchPhaseStationary)
            return YES;
    }
    return NO;
}
- (void)touchesBegan:(NSSet *)touches withEvent:(UIEvent *)event
{
    int all = (int)[[event allTouches] count];
    int x, y;
    if (_launcherActive) return;
    if (all > _maxTouches)
        _maxTouches = all;
    if (all > (int)[touches count])
        return; /* 后落的手指：不重置起点/长按标记，不跳 press */
    _touchStart = [[touches anyObject] locationInView:[self view]];
    _touchStartTime = CACurrentMediaTime();
    _longPressed = NO;
    [self hoverAt:_touchStart];
    if (!(_menuPanel && ![_menuPanel isHidden]) &&
        [self gamePoint:_touchStart x:&x y:&y]) {
        /* TITLE_B 滑杆拖动起点（GsWin5 press=hover） */
        if (_gswin5Active && _backend5)
            _backend5->ops->press(_backend5->impl, x, y);
        else
            ogs2_engine_press(_engine, x, y);
    }
    [super touchesBegan:touches withEvent:event];
}
- (void)touchesMoved:(NSSet *)touches withEvent:(UIEvent *)event
{
    if (_launcherActive) return;
    if ((int)[[event allTouches] count] > _maxTouches)
        _maxTouches = (int)[[event allTouches] count];
    if (_maxTouches < 2) /* 双指时不让 hover 在两指间乱跳 */
        [self hoverAt:[[touches anyObject] locationInView:[self view]]];
    [super touchesMoved:touches withEvent:event];
}
- (void)touchesEnded:(NSSet *)touches withEvent:(UIEvent *)event
{
    CGPoint p;
    CGFloat dy;
    if (_launcherActive) return;
    if ([self hasActiveTouches:event])
        return; /* 还有手指按着：等最后一指抬起再结算 */
    p = [[touches anyObject] locationInView:[self view]];
    dy = p.y - _touchStart.y;
    /* backlog 滚动条/滑杆拖动中抬手：只结束拖动，不再按位移
       结算下滑/点按（拖拇指到最新松手会误退 backlog） */
    BOOL wasDragging = !_gswin5Active && _engine &&
                       ogs2_engine_dragging(_engine);
    if (!_gswin5Active)
        ogs2_engine_release(_engine); /* 抬手只结束拖动，保留 hover
                                         （清 hover 会误触发 BOOK 淡出） */
    if (!wasDragging && !_longPressed && _maxTouches < 2) {
        /* 慢滑也算滚轮（长按取消只在手指基本不动时触发，
           移动后 recognizer 自行失败）；点按才限时+小位移，
           拖滑杆/滚动条松手不补点按误触。 */
        int sx = -1, sy = -1;
        BOOL haveStart = [self gamePoint:_touchStart x:&sx y:&sy];
        if (dy > 40 && haveStart && sy <= 48 && !_gswin5Active &&
            ogs2_engine_top_menu_show(_engine, 1)) {
            /* 顶部下拉调出原版顶部菜单，不推进 */
        } else if (dy < -40 && !_gswin5Active &&
                   ogs2_engine_top_menu_active(_engine)) {
            ogs2_engine_top_menu_show(_engine, 0); /* 上滑隐藏 */
        }
        else if (dy < -40) [self onSwipe:-1];
        else if (dy > 40) [self onSwipe:1];
        else if (CACurrentMediaTime() - _touchStartTime < 0.45 &&
                 fabs(p.x - _touchStart.x) < 24 && fabs(dy) < 24) {
            int x, y;
            if (_menuPanel && ![_menuPanel isHidden]) {
                if (!CGRectContainsPoint([_menuPanel frame], p) &&
                    !CGRectContainsPoint([_menuBtn frame], p))
                    [self hideMenuPanel];
            } else if ([self gamePoint:p x:&x y:&y]) {
                [self dispatchTapX:x y:y];
            }
        }
    }
    _longPressed = NO; _maxTouches = 0;
    [super touchesEnded:touches withEvent:event];
}
- (void)touchesCancelled:(NSSet *)touches withEvent:(UIEvent *)event
{
    if ([self hasActiveTouches:event])
        return;
    if (!_gswin5Active && _engine)
        ogs2_engine_release(_engine);
    _longPressed = NO; _maxTouches = 0;
    [super touchesCancelled:touches withEvent:event];
}

- (void)onChoice:(UIButton *)btn
{
    int x, y, w, h;
    if (_gswin5Active) return;
    ogs2_engine_choice_rect(_engine, (uint32_t)[btn tag], &x, &y, &w, &h);
    ogs2_engine_tap(_engine, x + w / 2, y + h / 2);
}

/* 壳系统菜单统一视觉（与桌面 Tab 同配色，和游戏金边/深色
   协调）：深色底、细金边、奶油字；不用系统 RoundedRect 蓝字。
   游戏内原版菜单不动。 */
- (void)styleShellButton:(UIButton *)btn
{
    [btn setBackgroundColor:
        [UIColor colorWithRed:0.15 green:0.13 blue:0.11 alpha:0.95]];
    [btn setTitleColor:[UIColor colorWithRed:0.93 green:0.91
                                        blue:0.85 alpha:1]
              forState:UIControlStateNormal];
    [btn setTitleColor:[UIColor colorWithRed:0.94 green:0.87
                                        blue:0.67 alpha:1]
              forState:UIControlStateHighlighted];
    [[btn layer] setCornerRadius:6];
    [[btn layer] setBorderWidth:1];
    [[btn layer] setBorderColor:
        [[UIColor colorWithRed:0.47 green:0.41 blue:0.27 alpha:1]
            CGColor]];
    [[btn titleLabel] setFont:[UIFont systemFontOfSize:15]];
}

/* 小菜单：编码 / 文字速度 / 缩放 / 音量点按循环切换 */
- (UIButton *)menuButton:(NSString *)title y:(CGFloat)y action:(SEL)action
{
    UIButton *btn = [UIButton buttonWithType:UIButtonTypeCustom];
    [btn setTitle:title forState:UIControlStateNormal];
    [btn setFrame:CGRectMake(10, y, 240, 36)];
    [self styleShellButton:btn];
    [btn addTarget:self action:action
  forControlEvents:UIControlEventTouchUpInside];
    return btn;
}

- (UIButton *)slotButtonAtX:(CGFloat)x y:(CGFloat)y
                     action:(SEL)action slot:(int)slot
{
    UIButton *btn = [UIButton buttonWithType:UIButtonTypeRoundedRect];
    [btn setFrame:CGRectMake(x, y, 50, 36)];
    [btn setTag:slot];
    [[btn titleLabel] setFont:[UIFont systemFontOfSize:14]];
    [btn addTarget:self action:action
  forControlEvents:UIControlEventTouchUpInside];
    return btn;
}

- (NSString *)menuStr:(int)item
{
    return [NSString stringWithUTF8String:ogs_menu_str(_menuLang, item)];
}
- (int)systemEncoding
{
    NSString *lang = [[NSLocale preferredLanguages] firstObject];
    return ogs_encoding_from_locale(lang ? [lang UTF8String] : NULL);
}
- (void)loadShellCfg
{
    NSString *path = [_docsDir stringByAppendingPathComponent:
        @"opengswin.cfg"];
    NSString *text = [NSString stringWithContentsOfFile:path
        encoding:NSUTF8StringEncoding error:NULL];
    ogs_shell_cfg_init(&_shellCfg);
    if (text)
        ogs_shell_cfg_parse([text UTF8String], &_shellCfg);
    _menuLang = _shellCfg.menu_language >= 0
        ? _shellCfg.menu_language : OGS_MENU_LANG_ZH;
    _longPressCancel = _shellCfg.long_press_cancel != 0;
    _encodingManual = _shellCfg.encoding >= 0;
    if (_shellCfg.scale >= 0)
        _gswin5Scale = _shellCfg.scale;
}
/* 六项落 Documents/opengswin.cfg。未启动游戏时只更新语言、
   其余保留读入值，防启动列表里切语言把速度/音量/缩放
   覆盖成引擎默认值；全屏 iOS 恒开，不写该键。 */
- (void)saveShellCfg
{
    NSString *path = [_docsDir stringByAppendingPathComponent:
        @"opengswin.cfg"];
    char text[512];
    int n;
    if (_started && _engine) {
        ogs2_settings *st = ogs2_engine_settings(_engine);
        _shellCfg.encoding = _encodingManual ? (int)st->encoding : -1;
        _shellCfg.text_speed_level = st->text_speed_level;
        _shellCfg.scale = (int)st->scale;
        _shellCfg.volume = st->volume;
        _gswin5Scale = (int)st->scale;
    }
    _shellCfg.fullscreen = -1;
    _shellCfg.menu_language = _menuLang;
    _shellCfg.long_press_cancel = _longPressCancel ? 1 : 0;
    n = ogs_shell_cfg_format(&_shellCfg, text, sizeof(text));
    if (n > 0)
        [[NSString stringWithUTF8String:text] writeToFile:path
            atomically:YES encoding:NSUTF8StringEncoding error:NULL];
}
- (void)menuLanguage
{
    _menuLang = (_menuLang + 1) % 3;
    [self saveShellCfg];
    [self refreshMenuTitles];
}

- (void)menuLongPressCancel
{
    _longPressCancel = !_longPressCancel;
    [self saveShellCfg];
    [self refreshMenuTitles];
}

- (void)refreshMenuTitles
{
    ogs2_settings *s = ogs2_engine_settings(_engine);
    NSArray *titles = [NSArray arrayWithObjects:
        [NSString stringWithFormat:@"%@: %@",
            [self menuStr:OGS_MI_ENCODING],
            s->encoding == OGS2_ENCODING_CP932 ? @"CP932" :
            s->encoding == OGS2_ENCODING_CP936 ? @"CP936" : @"UTF-8"],
        [NSString stringWithFormat:@"%@: %d ms",
            [self menuStr:OGS_MI_SPEED],
            (int[]){0, 20, 40, 60}[s->text_speed_level < 0 ? 0 :
                s->text_speed_level > 3 ? 3 : s->text_speed_level]],
        [NSString stringWithFormat:@"%@: %@",
            [self menuStr:OGS_MI_SCALE],
            [NSString stringWithUTF8String:
                s->scale == OGS2_SCALE_INTEGER
                    ? ogs_menu_integer[_menuLang]
                    : ogs_menu_fit[_menuLang]]],
        [NSString stringWithFormat:@"%@: %d",
            [self menuStr:OGS_MI_VOLUME], s->volume],
        [NSString stringWithFormat:@"%@: %@",
            [self menuStr:OGS_MI_LANGUAGE],
            [NSString stringWithUTF8String:
                ogs_menu_lang_name[_menuLang]]],
        [NSString stringWithFormat:@"%@: %@",
            [self menuStr:OGS_MI_LONG_PRESS_CANCEL],
            [NSString stringWithUTF8String:
                _longPressCancel ? ogs_menu_on[_menuLang]
                                 : ogs_menu_off[_menuLang]]],
        _menuLang == OGS_MENU_LANG_JA ? @"閉じる" :
        _menuLang == OGS_MENU_LANG_EN ? @"Close" : @"关闭", nil];
    NSUInteger i;
    for (i = 0; i < [titles count] && i < [_menuButtons count]; i++)
        [[_menuButtons objectAtIndex:i]
            setTitle:[titles objectAtIndex:i]
            forState:UIControlStateNormal];
    {
        static const int cmdItems[11] = {
            OGS_MI_AUTO, OGS_MI_SKIP, OGS_MI_SAVE, OGS_MI_LOAD,
            OGS_MI_GAME_SETTINGS, OGS_MI_BACKLOG, OGS_MI_HIDE,
            OGS_MI_TITLE, OGS_MI_QUICK_SAVE, OGS_MI_QUICK_LOAD,
            OGS_MI_GALLERY };
        for (i = 0; i < [_menuCmdButtons count] && i < 11; i++)
            [[_menuCmdButtons objectAtIndex:i]
                setTitle:[self menuStr:cmdItems[i]]
                forState:UIControlStateNormal];
        if (_menuTitleLabel)
            [_menuTitleLabel setText:[NSString stringWithUTF8String:
                ogs_menu_title[_menuLang]]];
        if (_menuHoldBtn)
            [_menuHoldBtn setTitle:[self menuStr:OGS_MI_HOLD_FF]
                          forState:UIControlStateNormal];
        if (_menuListBtn)
            [_menuListBtn setTitle:[self menuStr:OGS_MI_GAME_LIST]
                          forState:UIControlStateNormal];
        if (_menuExitBtn)
            [_menuExitBtn setTitle:[self menuStr:OGS_MI_QUIT]
                          forState:UIControlStateNormal];
    }
    for (i = 0; i < [_saveSlotButtons count]; i++) {
        /* 存在判定与读档同源（含旧平铺迁移位置），不显示假空槽；
           GsWin5 无落盘槽位，标题用 —，点按说明快照现状 */
        BOOL exists = !_gswin5Active &&
                      [self saveDataForSlot:(int)i] != nil;
        [[_saveSlotButtons objectAtIndex:i]
            setTitle:_gswin5Active ? @"—" :
                [NSString stringWithFormat:@"存%lu",
                    (unsigned long)(i + 1)]
            forState:UIControlStateNormal];
        [[_loadSlotButtons objectAtIndex:i]
            setTitle:_gswin5Active ? @"—" :
                [NSString stringWithFormat:exists ? @"读%lu" : @"空%lu",
                    (unsigned long)(i + 1)]
            forState:UIControlStateNormal];
    }
}

- (void)toggleMenu
{
    BOOL created = (_menuPanel == nil);
    if (created) {
        UIButton *btn;
        CGFloat panelH = [[self view] bounds].size.height - 50;
        if (panelH > 670) panelH = 670;
        if (panelH < 200) panelH = 200;
        _menuPanel = [[OGSMenuScrollView alloc]
            initWithFrame:CGRectMake(10, 40, 260, panelH)];
        [(UIScrollView *)_menuPanel setContentSize:CGSizeMake(260, 670)];
        /* 按钮按下立即送达：默认 delaysContentTouches 会拖住
           TouchDown，长按计时/按住快进都晚一拍 */
        [(UIScrollView *)_menuPanel setDelaysContentTouches:NO];
        /* canCancel 必须 YES 且用 OGSMenuScrollView：默认
           touchesShouldCancelInContentView: 对 UIControl 返回
           NO，只开 canCancel 从按钮上起手仍滚不动（真机反馈，
           边缘能滚按钮上不能）。长按 CG鉴赏靠
           galleryTouchScrollCancel 保计时器：滚动接管发
           TouchCancel 不清计时，触发时核对偏移防误触。 */
        [(UIScrollView *)_menuPanel setCanCancelContentTouches:YES];
        [(UIScrollView *)_menuPanel setShowsVerticalScrollIndicator:YES];
        [(UIScrollView *)_menuPanel setAlwaysBounceVertical:YES];
        [_menuPanel setBackgroundColor:
            [UIColor colorWithRed:0.07 green:0.07 blue:0.11 alpha:0.94]];
        [[_menuPanel layer] setCornerRadius:10];
        [[_menuPanel layer] setBorderWidth:1];
        [[_menuPanel layer] setBorderColor:
            [[UIColor colorWithRed:0.59 green:0.50 blue:0.33 alpha:1]
                CGColor]];
        { /* 标题 + build（小字，真机核对版本） */
            UILabel *title = [[UILabel alloc]
                initWithFrame:CGRectMake(14, 8, 150, 24)];
            _menuTitleLabel = title;
            [title setText:[NSString stringWithUTF8String:
                ogs_menu_title[_menuLang]]];
            [title setTextColor:[UIColor colorWithRed:0.91 green:0.86
                                                  blue:0.75 alpha:1]];
            [title setBackgroundColor:[UIColor clearColor]];
            [title setFont:[UIFont systemFontOfSize:17]];
            [_menuPanel addSubview:title];
            UILabel *buildLabel = [[UILabel alloc]
                initWithFrame:CGRectMake(150, 12, 100, 20)];
            [buildLabel setText:[self buildHash]];
            [buildLabel setTextAlignment:NSTextAlignmentRight];
            [buildLabel setTextColor:
                [UIColor colorWithWhite:0.55 alpha:1]];
            [buildLabel setBackgroundColor:[UIColor clearColor]];
            [buildLabel setFont:[UIFont systemFontOfSize:11]];
            [_menuPanel addSubview:buildLabel];
            [buildLabel release];
        }
        /* 设置四项（点按循环） */
        btn = [self menuButton:@"" y:40 action:@selector(menuEncoding)];
        [_menuPanel addSubview:btn]; [_menuButtons addObject:btn];
        btn = [self menuButton:@"" y:82 action:@selector(menuSpeed)];
        [_menuPanel addSubview:btn]; [_menuButtons addObject:btn];
        btn = [self menuButton:@"" y:124 action:@selector(menuScale)];
        [_menuPanel addSubview:btn]; [_menuButtons addObject:btn];
        btn = [self menuButton:@"" y:166 action:@selector(menuVolume)];
        [_menuPanel addSubview:btn]; [_menuButtons addObject:btn];
        btn = [self menuButton:@"" y:208 action:@selector(menuLanguage)];
        [_menuPanel addSubview:btn]; [_menuButtons addObject:btn];
        btn = [self menuButton:@"" y:250
                        action:@selector(menuLongPressCancel)];
        [_menuPanel addSubview:btn]; [_menuButtons addObject:btn];
        /* 常用命令两列：只留有用项。删：重播logo/首运行重置
           （诊断）、上一选择肢、4 槽存读按钮（与存档画面重复）。 */
        {
            NSArray *cmds = [NSArray arrayWithObjects:
                @"自动", @"跳过",
                @"存档画面", @"读档画面",
                @"设置", @"回想",
                @"隐藏窗口", @"回标题",
                @"快存", @"快读", @"CG鉴赏", nil];
            SEL acts[11] = { @selector(cmdAuto), @selector(cmdSkip),
                @selector(cmdSave), @selector(cmdLoad),
                @selector(cmdConfig), @selector(cmdBacklog),
                @selector(cmdHide), @selector(cmdTitle),
                @selector(cmdQuickSave), @selector(cmdQuickLoad),
                @selector(cmdGallery) };
            int ci;
            for (ci = 0; ci < 11; ci++) {
                UIButton *cb = [UIButton buttonWithType:UIButtonTypeCustom];
                [cb setTitle:[cmds objectAtIndex:ci]
                    forState:UIControlStateNormal];
                [cb setFrame:CGRectMake(10 + (ci % 2) * 125,
                                        298 + (ci / 2) * 42, 115, 36)];
                [self styleShellButton:cb];
                [cb addTarget:self action:acts[ci]
             forControlEvents:UIControlEventTouchUpInside];
                if (ci == 10) { /* CG鉴赏长按后门：强制进+全解锁。
                    不能用 UILongPressGestureRecognizer：主画面已有
                    0.45s 长按取消手势，默认手势互斥，先识别的
                    把按钮 0.6s 长按挤失败，松手只剩短按被未
                    通关挡（真机实测）。改 TouchDown 计时器，
                    不参与手势竞争。 */
                    [cb addTarget:self action:@selector(galleryTouchDown)
                 forControlEvents:UIControlEventTouchDown];
                    [cb addTarget:self action:@selector(galleryTouchCancel)
                 forControlEvents:UIControlEventTouchUpOutside];
                    [cb addTarget:self
                           action:@selector(galleryTouchScrollCancel)
                 forControlEvents:UIControlEventTouchCancel];
                }
                [_menuPanel addSubview:cb];
                [_menuCmdButtons addObject:cb];
            }
            UIButton *hold = [UIButton buttonWithType:UIButtonTypeCustom];
            [hold setTitle:@"按住快进" forState:UIControlStateNormal];
            _menuHoldBtn = hold;
            /* y550：508 是命令网格末行（CG鉴赏），此前按住快进
               整行盖住鉴赏钮，看不见也长按不到（真机反馈） */
            [hold setFrame:CGRectMake(10, 550, 240, 36)];
            [self styleShellButton:hold];
            [hold addTarget:self action:@selector(ctrlDown)
           forControlEvents:UIControlEventTouchDown];
            [hold addTarget:self action:@selector(ctrlUp)
           forControlEvents:UIControlEventTouchUpInside |
                            UIControlEventTouchUpOutside |
                            UIControlEventTouchCancel];
            [_menuPanel addSubview:hold];
        }
        btn = [self menuButton:@"" y:592
                        action:@selector(returnToLauncher)];
        _menuListBtn = btn;
        [btn setFrame:CGRectMake(10, 592, 115, 36)];
        [_menuPanel addSubview:btn];
        btn = [self menuButton:@"" y:592
                        action:@selector(cmdExit)];
        _menuExitBtn = btn;
        [btn setFrame:CGRectMake(135, 592, 115, 36)];
        [_menuPanel addSubview:btn];
        btn = [self menuButton:@"" y:634 action:@selector(toggleMenu)];
        [_menuPanel addSubview:btn];
        [_menuButtons addObject:btn];
        [[self view] addSubview:_menuPanel];
    }
    /* 每次打开按当前窗口高重算面板高（旋转/分屏后旧高度会让
       底部项够不着又滚不动）；内容高固定 670 */
    {
        CGFloat panelH = [[self view] bounds].size.height - 50;
        if (panelH > 670) panelH = 670;
        if (panelH < 200) panelH = 200;
        [_menuPanel setFrame:CGRectMake(10, 40, 260, panelH)];
        [(UIScrollView *)_menuPanel
            setContentSize:CGSizeMake(260, 670)];
    }
    /* 首次创建直接显示（新建 view 默认不隐藏，再 toggle 会误藏） */
    [_menuPanel setHidden:created ? NO : ![_menuPanel isHidden]];
    if (![_menuPanel isHidden])
        [(UIScrollView *)_menuPanel flashScrollIndicators];
    if ([_menuPanel isHidden])
        [self clearCtrl];
    [self refreshMenuTitles];
}

- (NSString *)commandName:(int)cmd
{
    switch (cmd) {
    case 1:  return @"存档画面";
    case 2:  return @"读档画面";
    case 3:  return @"设置";
    case 4:  return @"回标题";
    case 5:  return @"回想";
    case 6:  return @"隐藏窗口";
    case 7:  return @"重播logo";
    case 10: return @"CG鉴赏";
    case 11: return @"退出游戏";
    case 12: return @"上一选择肢";
    case 13: return @"快存";
    case 14: return @"快读";
    case 15: return @"首运行重置";
    case 16: return @"CG鉴赏（长按全解锁）";
    default: return @"该命令";
    }
}

/* 命令被原版谓词挡下时不再静默：flash 提示 + 诊断日志，面板不关
   （可换时机重试）。成功关面板。 */
- (void)commandFailed:(NSString *)name
{
    [self flashMessage:[NSString stringWithFormat:
        @"%@ 当前不可用（被游戏状态挡下）", name]];
    if (_gswin5Active && _backend5) {
        ogs5_backend_state st;
        ogs5_backend_get_state(_backend5->impl, &st);
        [self diagLog:[NSString stringWithFormat:
            @"命令失败 %@ GsWin5 wait=%d events=%llu scene=%s",
            name, st.wait_kind, (unsigned long long)st.events,
            st.scene]];
    } else {
        [self diagLog:[NSString stringWithFormat:
            @"命令失败 %@ script=%s status=%s", name,
            ogs2_engine_script_name(_engine),
            ogs2_engine_status(_engine)]];
    }
}

/* GsWin5 未接项如实说明，不冒充成功、不推进游戏 */
- (void)unavailable5:(NSString *)name
{
    [self flashMessage:[NSString stringWithFormat:
        @"%@：GsWin5 尚未实现", name]];
    [self diagLog:[NSString stringWithFormat:
        @"命令未实现 %@（GsWin5）", name]];
}

- (void)runCommand:(int)cmd
{
    int ok;
    if (_gswin5Active && _backend5)
        ok = _backend5->ops->command(_backend5->impl, cmd);
    else
        ok = ogs2_engine_command(_engine, cmd);
    if (ok) {
        [self hideMenuPanel];
        if (_gswin5Active && (cmd == 13 || cmd == 14))
            [self flashMessage:cmd == 13
                ? @"已快存（SAVE/data127.sav）"
                : @"已快读"];
    } else if (cmd == 10 && !_gswin5Active &&
               strcmp(ogs2_engine_script_name(_engine), "TITLE") == 0) {
        /* 主菜单短按 CG鉴赏未通关：说清原因和长按后门，
           不再笼统报“被游戏状态挡下” */
        [self flashMessage:@"CG鉴赏未通关不能进，长按「CG鉴赏」可强制全解锁"];
        [self diagLog:@"命令失败 CG鉴赏短按未通关（TITLE）"];
    } else {
        [self commandFailed:[self commandName:cmd]];
    }
}
- (void)cmdSave { [self runCommand:1]; }
- (void)cmdLoad { [self runCommand:2]; }
- (void)cmdConfig { [self runCommand:3]; }
- (void)cmdTitle { [self runCommand:4]; } /* SYSG500 回标题确认 */
- (void)cmdExit { [self runCommand:11]; } /* SYSG500 退出确认，是后 done */
- (void)cmdLogo
{
    if (_gswin5Active) { [self unavailable5:@"重播logo"]; return; }
    if (ogs2_engine_command(_engine, 7)) {
        [self hideMenuPanel];
        [self saveSystem]; /* G70=0 落盘 */
        [self diagLog:@"重播logo：清 G70 回 TITLE"];
    } else {
        [self commandFailed:@"重播logo"];
    }
}
- (void)cmdFirstRunReset
{
    if (_gswin5Active) { [self unavailable5:@"首运行重置"]; return; }
    if (ogs2_engine_command(_engine, 15)) {
        [self hideMenuPanel];
        [self saveSystem]; /* G70/G100=0 落盘，杀进程也保持首运行 */
        [self flashMessage:@"已重置为首运行：logo 与 OP 将重演"];
        [self diagLog:@"首运行重置：清 G70+G100 回 TITLE"];
    } else {
        [self commandFailed:@"首运行重置"];
    }
}
- (void)cmdBacklog { [self runCommand:5]; }
- (void)cmdQuickSave { [self runCommand:13]; }
- (void)cmdQuickLoad { [self runCommand:14]; }
- (void)cmdPrevChoice { [self runCommand:12]; }
/* CG鉴赏短按：主菜单未通关不进（提示见 runCommand），
   游戏中是道具 ITEM。长按已触发时松手不补短按。 */
- (void)cmdGallery
{
    [_galleryHoldTimer invalidate];
    _galleryHoldTimer = nil;
    if (_galleryHoldFired) {
        _galleryHoldFired = NO;
        return;
    }
    [self runCommand:10];
}
- (void)galleryTouchDown
{
    _galleryHoldFired = NO;
    _galleryTouchOffsetY =
        [(UIScrollView *)_menuPanel contentOffset].y;
    [_galleryHoldTimer invalidate];
    /* 必须进 CommonModes：按钮在 UIScrollView 里，按住时
       runloop 在 UITrackingRunLoopMode，默认模式定时器不触发，
       要等松手才补发——长按永远判不出来。 */
    _galleryHoldTimer = [NSTimer timerWithTimeInterval:0.6
        target:self selector:@selector(galleryHoldTimerFired)
        userInfo:nil repeats:NO];
    [[NSRunLoop mainRunLoop] addTimer:_galleryHoldTimer
                              forMode:NSRunLoopCommonModes];
}
/* 滚动接管发 TouchCancel：不清计时（手指微动长按仍成立），
   是否真滚动在触发时按偏移核对 */
- (void)galleryTouchScrollCancel
{
}
/* 主画面长按/双指手势不抢菜单面板内触摸，否则与菜单滚动
   pan 竞争、菜单经常滚不动 */
- (BOOL)gestureRecognizer:(UIGestureRecognizer *)g
       shouldReceiveTouch:(UITouch *)touch
{
    if (_menuPanel && ![_menuPanel isHidden] &&
        [touch view] && [[touch view] isDescendantOfView:_menuPanel])
        return NO;
    return YES;
}
- (void)galleryHoldTimerFired
{
    _galleryHoldTimer = nil;
    /* 已真滚动（偏移变 >12）或手指已抬起（pan 已结束且按钮
       不再 tracking）则不触发，防滚菜单误进鉴赏 */
    if (fabs([(UIScrollView *)_menuPanel contentOffset].y -
             _galleryTouchOffsetY) > 12)
        return;
    {
        UIGestureRecognizerState st =
            [[(UIScrollView *)_menuPanel panGestureRecognizer] state];
        UIButton *gb = [_menuCmdButtons count] > 10
            ? [_menuCmdButtons objectAtIndex:10] : nil;
        if (![gb isTracking] &&
            st != UIGestureRecognizerStateBegan &&
            st != UIGestureRecognizerStateChanged)
            return;
    }
    _galleryHoldFired = YES; /* 松手 TouchUpInside 不补短按 */
    [self runCommand:16]; /* 长按强制进 CG鉴赏+全解锁（不写存档） */
}
- (void)galleryTouchCancel
{
    [_galleryHoldTimer invalidate];
    _galleryHoldTimer = nil;
    _galleryHoldFired = NO;
}
- (void)cmdHide { [self runCommand:6]; }
- (void)cmdAuto
{
    if (_gswin5Active) { [self runCommand:8]; return; }
    if (ogs2_engine_toggle_auto(_engine))
        [self hideMenuPanel];
    else
        [self commandFailed:@"自动"];
}
- (void)cmdSkip
{
    if (_gswin5Active) { [self runCommand:9]; return; }
    if (ogs2_engine_toggle_skip(_engine))
        [self hideMenuPanel];
    else
        [self commandFailed:@"快进"];
}
- (void)ctrlDown
{
    _ctrlHeld = YES;
    if (_gswin5Active && _backend5)
        ogs5_backend_set_ctrl_skip(_backend5->impl, 1);
    else if (_engine)
        ogs2_engine_set_ctrl_skip(_engine, 1);
}
- (void)ctrlUp { [self clearCtrl]; }
- (void)menuEncoding
{
    ogs2_settings *s = ogs2_engine_settings(_engine);
    s->encoding = (ogs2_text_encoding)((s->encoding + 1) % 3);
    _encodingManual = YES;
    if (_gswin5Active && _backend5)
        ogs5_backend_set_encoding(_backend5->impl, (int)s->encoding);
    [self saveShellCfg]; /* 编码只在 cfg，改完即落盘防杀进程丢失 */
    [self refreshMenuTitles];
}
- (void)menuSpeed
{
    ogs2_settings *s;
    if (_gswin5Active) { [self unavailable5:@"文字速度"]; return; }
    s = ogs2_engine_settings(_engine);
    s->text_speed_level = (s->text_speed_level + 1) % 4; /* level 单源 */
    s->text_speed = s->text_speed_level * 20;
    [self saveShellCfg];
    [self saveSystem]; /* 镜像 System.sav 260，与安卓/桌面一致即时落盘 */
    [self refreshMenuTitles];
}
- (void)menuScale
{
    ogs2_settings *s = ogs2_engine_settings(_engine);
    s->scale = s->scale == OGS2_SCALE_INTEGER ? OGS2_SCALE_FIT
                                              : OGS2_SCALE_INTEGER;
    _gswin5Scale = (int)s->scale;
    [self saveShellCfg]; /* 缩放只在 cfg，改完即落盘 */
    /* presentFrame 查 _lastScale，缩放切换下一帧即时重贴 */
    [self refreshMenuTitles];
}
- (void)menuVolume
{
    ogs2_settings *s = ogs2_engine_settings(_engine);
    s->volume = (s->volume + 25) % 125;
    if (s->volume > 100)
        s->volume = 0;
    if (_gswin5Active && _backend5)
        ogs5_backend_set_volume(_backend5->impl, s->volume);
    else
        ogs2_engine_apply_volume(_engine);
    [self saveShellCfg];
    [self saveSystem]; /* 镜像 System.sav 268，即时落盘 */
    [self refreshMenuTitles];
}

/* 存档：ogs2_engine_save 两段式（先算大小再写），
   写到 Documents/saves/data%02d.sav */
- (void)onSaveSlot:(UIButton *)btn
{
    int slot = (int)[btn tag];
    size_t need = 0, written = 0;
    uint8_t *buf;
    NSData *data;
    NSString *dir, *path;
    if (_gswin5Active) {
        if ([self gswin5SaveSlot:slot isLoad:0]) {
            [self flashMessage:[NSString stringWithFormat:
                                    @"已存档到槽位 %d", slot + 1]];
            [self hideMenuPanel];
        } else
            [self flashMessage:[NSString stringWithFormat:
                                    @"存档失败（槽位 %d）", slot + 1]];
        [self refreshMenuTitles];
        return;
    }
    if (ogs2_engine_save(_engine, NULL, 0, &need) != OGS2_OK || need == 0) {
        [self flashMessage:[NSString stringWithFormat:
                                @"存档失败（槽位 %d）", slot + 1]];
        return;
    }
    buf = (uint8_t *)malloc(need);
    if (!buf ||
        ogs2_engine_save(_engine, buf, need, &written) != OGS2_OK ||
        written == 0 || written > need) {
        free(buf);
        [self flashMessage:[NSString stringWithFormat:
                                @"存档失败（槽位 %d）", slot + 1]];
        return;
    }
    data = [NSData dataWithBytes:buf length:written];
    free(buf);
    dir = [self saveDirPath];
    [[NSFileManager defaultManager] createDirectoryAtPath:dir
                              withIntermediateDirectories:YES
                                               attributes:nil error:NULL];
    path = [self savePathForSlot:slot];
    if ([data writeToFile:path atomically:YES]) {
        [self flashMessage:[NSString stringWithFormat:
                                @"已存档到槽位 %d", slot + 1]];
        [self hideMenuPanel];
    } else {
        [self flashMessage:[NSString stringWithFormat:
                                @"存档写入失败（槽位 %d）", slot + 1]];
    }
    [self refreshMenuTitles];
}

- (void)onLoadSlot:(UIButton *)btn
{
    int slot = (int)[btn tag];
    NSData *data;
    if (_gswin5Active) {
        if ([self gswin5SaveSlot:slot isLoad:1]) {
            [self flashMessage:[NSString stringWithFormat:
                                    @"已读取槽位 %d", slot + 1]];
            [self hideMenuPanel];
        } else
            [self flashMessage:[NSString stringWithFormat:
                                    @"槽位 %d 为空或读档失败", slot + 1]];
        [self refreshMenuTitles];
        return;
    }
    data = [self saveDataForSlot:slot];
    if (!data || [data length] == 0) {
        [self flashMessage:[NSString stringWithFormat:
                                @"槽位 %d 为空", slot + 1]];
        [self refreshMenuTitles];
        return;
    }
    if (ogs2_engine_load(_engine, [data bytes], [data length]) == OGS2_OK) {
        ogs2_engine_apply_volume(_engine);
        [self flashMessage:[NSString stringWithFormat:
                                @"已读取槽位 %d", slot + 1]];
        [self hideMenuPanel];
    } else {
        [self flashMessage:[NSString stringWithFormat:
                                @"读档失败（槽位 %d）", slot + 1]];
    }
    [self refreshMenuTitles];
}

- (void)viewDidLayoutSubviews
{
    [super viewDidLayoutSubviews];
    if (_menuBtn) {
        CGFloat x = 0, y = 0;
        /* 刘海/圆角安全区（iOS 11+，旧系统退回 0,0） */
        if ([[self view] respondsToSelector:@selector(safeAreaInsets)]) {
            UIEdgeInsets insets = [[self view] safeAreaInsets];
            x = insets.left;
            y = insets.top;
        }
        [_menuBtn setFrame:CGRectMake(x, y, 64, 36)];
    }
    if (_menuPanel) {
        CGFloat panelH = [[self view] bounds].size.height - 50;
        CGFloat px = 10, py = 40;
        if ([[self view] respondsToSelector:@selector(safeAreaInsets)]) {
            UIEdgeInsets insets = [[self view] safeAreaInsets];
            px += insets.left;
            py += insets.top;
            panelH -= insets.top + insets.bottom;
        }
        if (panelH > 520) panelH = 520;
        if (panelH < 200) panelH = 200;
        [_menuPanel setFrame:CGRectMake(px, py, 260, panelH)];
    }
    if (_launcherView && _launcherActive) {
        [_launcherView setFrame:[[self view] bounds]];
        [self layoutLauncherCards];
    }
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
    [NSObject cancelPreviousPerformRequestsWithTarget:self
                                             selector:@selector(bootDeferred)
                                               object:nil];
    [_link invalidate];
    [_galleryHoldTimer invalidate];
    [[NSNotificationCenter defaultCenter] removeObserver:self];
    [self saveSystem];
    [self stopAudio]; /* 先销毁队列再释放引擎，回调 user 不悬空 */
    [self teardownBackend5];
    ogs2_engine_free(_engine);
    ogs2_atlas_free(&_atlas);
    free(_rgba);
    [_pakData release];
    [_looseData release];
    [_docsDir release];
    [_bundleGameDir release];
    [_flashMessage release];
    [_menuButtons release];
    [_saveSlotButtons release];
    [_loadSlotButtons release];
    [_choiceButtons release];
    [_choiceLabels release];
    [_backlogLabels release];
    [_loadData release];
    [_imageView release];
    [_msgLabel release];
    [_msg2Label release];
    [_descLabel release];
    [_nameLabel release];
    [_statusLabel release];
    [_menuPanel release];
    [_launcherReason release];
    [_launcherCards release];
    [_launcherStatus release];
    [_launcherScroll release];
    [_launcherView release];
    [_saveSubdir release];
    [_entryRoots release];
    free(_games);
    [super dealloc];
}
@end
