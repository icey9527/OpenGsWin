package com.icey9527.opengswin;

import android.app.Activity;
import android.content.pm.PackageManager;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.Rect;
import android.graphics.RectF;
import android.media.AudioFormat;
import android.media.AudioManager;
import android.media.AudioTrack;
import android.os.Build;
import android.os.Bundle;
import android.os.Environment;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.View;
import android.view.Window;
import android.view.WindowManager;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.nio.charset.Charset;
import java.util.ArrayList;
import java.util.List;

/** OpenGsWin 安卓壳：SurfaceView 软件贴帧（RGB565 等比铺满/整数倍），
 *  系统字体文字叠加，触摸映射与 iOS 一致（点按确认、长按/双指取消、
 *  上滑回想、下滑推进；backlog 单指下滑到最新/点空白退出，
 *  返回键/长按/双指退出保留），左上角折叠菜单，AudioTrack 拉 PCM。
 *  资源根：外部文件目录 game/、Documents/OpenGsWin/game/、
 *  OpenGsWin/game/（子文件夹一个游戏+game.ini，或平铺 pak）。 */
public class MainActivity extends Activity implements SurfaceHolder.Callback {
    static { System.loadLibrary("opengswin"); }

    private native void nativeInit(String[] roots, String[] flats,
                                   String saveBase, String cfgPath,
                                   String sysLang);
    private native void nativeRescan();
    private native void nativeUpdate(int dtMs);
    private native int nativeFrame(short[] pixels);
    private native void nativeTap(int x, int y);
    private native void nativeCancel(int x, int y);
    private native int nativeTopMenu(int show); /* 1开 0关 -1查 */
    private native void nativeWheel(int dir, int x, int y);
    private native void nativeHover(int x, int y);
    private native void nativePress(int x, int y);
    private native void nativeRelease();
    private native int nativeCommand(int cmd);
    private native void nativePause();
    private native int nativeState();
    private native void nativeAudio(short[] buf);
    private native void nativeMenu(int act);
    private native String nativeMenuState();
    private native String nativeOverlay();

    private static final int W = 800, H = 600;
    private SurfaceView view;
    private Bitmap bitmap;
    private short[] pixels = new short[W * H];
    private Thread renderThread, audioThread;
    private volatile boolean running;
    private AudioTrack track;

    /* 画面矩形（等比铺满，黑边不进引擎） */
    private float dstX, dstY, dstW, dstH, scale = 1f;
    private int viewW, viewH;

    /* 手势 */
    private float downX, downY;
    private long downMs;
    private int maxPointers;
    private boolean gestureActive;

    /* 折叠菜单 */
    private boolean menuOpen;
    private int menuDownIdx = -1;
    private long menuDownMs;
    /* 壳菜单语言 zh/ja/en，默认中文，存 opengswin.cfg */
    private int menuLang = 0;
    private boolean longPressCancel = true; /* 长按返回上级开关，cfg */
    private File cfgFile;
    private static final String[][] MENU_LABELS = {
        { "文字编码", "文字速度", "画面缩放", "主音量", "自动阅读",
          "跳过", "存档画面", "读档画面", "原版游戏设置", "回想",
          "隐藏窗口", "回标题", "CG鉴赏", "游戏列表/重新扫描", "菜单语言",
          "长按返回上级", "关闭菜单" },
        { "文字コード", "文字速度", "画面スケール", "主音量", "オート",
          "スキップ", "セーブ画面", "ロード画面", "原版ゲーム設定",
          "バックログ", "ウィンドウ非表示", "タイトルへ", "鑑賞",
          "ゲーム一覧/再スキャン", "メニュー言語", "長押しで戻る",
          "閉じる" },
        { "Encoding", "Text speed", "Scale", "Volume", "Auto",
          "Skip", "Save", "Load", "Game settings", "Backlog",
          "Hide window", "Title", "Gallery", "Game list / rescan",
          "Menu language", "Long-press back", "Close" }
    };
    private static final String[] LANG_NAMES = {"中文", "日本語", "English"};
    private static final String[] LANG_CODES = {"zh", "ja", "en"};
    private void loadShellCfg() {
        try {
            FileInputStream in = new FileInputStream(cfgFile);
            byte[] buf = new byte[4096];
            int n = in.read(buf); in.close();
            String text = new String(buf, 0, Math.max(0, n), "UTF-8");
            for (String line : text.split("\n")) {
                String t = line.trim();
                if (t.startsWith("menu_language=")) {
                    String v = t.substring(14).trim();
                    for (int i = 0; i < 3; i++)
                        if (LANG_CODES[i].equals(v)) menuLang = i;
                }
                if (t.startsWith("long_press_cancel="))
                    longPressCancel =
                        !"0".equals(t.substring(18).trim());
            }
        } catch (Exception ignored) {}
    }
    /* 只改 menu_language 一行，保留 native 写的编码/速度/
       缩放/音量等键（旧实现整文件覆盖会把它们全抹掉） */
    private void saveShellCfg() {
        try {
            StringBuilder sb = new StringBuilder();
            boolean done = false, doneLp = false;
            try {
                FileInputStream in = new FileInputStream(cfgFile);
                byte[] buf = new byte[4096];
                int n = in.read(buf); in.close();
                String text = new String(buf, 0, Math.max(0, n), "UTF-8");
                for (String line : text.split("\n")) {
                    String t = line.trim();
                    if (t.startsWith("menu_language=")) {
                        sb.append("menu_language=")
                          .append(LANG_CODES[menuLang]).append("\n");
                        done = true;
                    } else if (t.startsWith("long_press_cancel=")) {
                        sb.append("long_press_cancel=")
                          .append(longPressCancel ? "1" : "0")
                          .append("\n");
                        doneLp = true;
                    } else if (t.length() > 0) {
                        sb.append(t).append("\n");
                    }
                }
            } catch (Exception ignored) {}
            if (!done) {
                if (sb.length() == 0)
                    sb.append("# OpenGsWin shell settings\n");
                sb.append("menu_language=")
                  .append(LANG_CODES[menuLang]).append("\n");
            }
            if (!doneLp)
                sb.append("long_press_cancel=")
                  .append(longPressCancel ? "1" : "0").append("\n");
            FileOutputStream out = new FileOutputStream(cfgFile);
            out.write(sb.toString().getBytes("UTF-8"));
            out.close();
        } catch (Exception ignored) {}
    }

    @Override protected void onCreate(Bundle saved) {
        super.onCreate(saved);
        requestWindowFeature(Window.FEATURE_NO_TITLE);
        getWindow().setFlags(WindowManager.LayoutParams.FLAG_FULLSCREEN,
                             WindowManager.LayoutParams.FLAG_FULLSCREEN);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        view = new SurfaceView(this);
        view.getHolder().addCallback(this);
        view.setFocusable(true);
        setContentView(view);
        bitmap = Bitmap.createBitmap(W, H, Bitmap.Config.RGB_565);

        if (Build.VERSION.SDK_INT >= 23 &&
            checkSelfPermission("android.permission.READ_EXTERNAL_STORAGE")
                != PackageManager.PERMISSION_GRANTED) {
            requestPermissions(new String[]{
                "android.permission.READ_EXTERNAL_STORAGE",
                "android.permission.WRITE_EXTERNAL_STORAGE"}, 1);
        }
        initNative();
    }

    private void initNative() {
        List<String> roots = new ArrayList<String>();
        List<String> flats = new ArrayList<String>();
        File extFiles = getExternalFilesDir(null);
        cfgFile = new File(extFiles != null ? extFiles : getFilesDir(),
                           "opengswin.cfg");
        loadShellCfg();
        String ext = Environment.getExternalStorageDirectory().getAbsolutePath();
        if (extFiles != null) roots.add(new File(extFiles, "game").getAbsolutePath());
        roots.add(ext + "/Documents/OpenGsWin/game");
        roots.add(ext + "/OpenGsWin/game");
        if (extFiles != null) flats.add(extFiles.getAbsolutePath());
        flats.add(ext + "/Documents/OpenGsWin");
        flats.add(ext + "/OpenGsWin");
        String saveBase = extFiles != null
            ? new File(extFiles, "saves").getAbsolutePath()
            : new File(getFilesDir(), "saves").getAbsolutePath();
        /* 尽量建好 Documents 目录方便用户拷 pak（无权限时静默） */
        new File(ext + "/Documents/OpenGsWin/game").mkdirs();
        nativeInit(roots.toArray(new String[0]),
                   flats.toArray(new String[0]), saveBase,
                   cfgFile.getAbsolutePath(),
                   java.util.Locale.getDefault().getLanguage());
    }

    @Override public void onRequestPermissionsResult(int code, String[] perms,
                                                     int[] grants) {
        nativeRescan(); /* 授权后重扫 Documents */
    }

    @Override protected void onPause() {
        super.onPause();
        nativePause();
    }

    @Override public void surfaceCreated(SurfaceHolder holder) {
        running = true;
        startAudio();
        renderThread = new Thread(new Runnable() {
            public void run() { renderLoop(); }
        }, "opengswin-render");
        renderThread.start();
    }

    @Override public void surfaceChanged(SurfaceHolder holder, int fmt,
                                         int w, int h) {
        viewW = w; viewH = h;
        computeDst();
    }

    @Override public void surfaceDestroyed(SurfaceHolder holder) {
        running = false;
        nativePause();
        if (track != null) {
            try { track.pause(); track.flush(); track.release(); }
            catch (Exception ignored) {}
            track = null;
        }
        joinQuiet(renderThread); joinQuiet(audioThread);
    }

    private void joinQuiet(Thread t) {
        if (t == null) return;
        try { t.join(500); } catch (InterruptedException ignored) {}
    }

    private void computeDst() {
        if (viewW <= 0 || viewH <= 0) return;
        boolean integer = (nativeState() & 8) != 0;
        float fit = Math.min(viewW / (float) W, viewH / (float) H);
        if (integer) {
            int s = (int) Math.min(viewW / W, viewH / H);
            scale = s >= 1 ? s : fit;
        } else scale = fit;
        dstW = W * scale; dstH = H * scale;
        dstX = (viewW - dstW) / 2f; dstY = (viewH - dstH) / 2f;
    }

    private void startAudio() {
        int minBuf = AudioTrack.getMinBufferSize(44100,
            AudioFormat.CHANNEL_OUT_STEREO, AudioFormat.ENCODING_PCM_16BIT);
        if (minBuf <= 0) minBuf = 8192;
        track = new AudioTrack(AudioManager.STREAM_MUSIC, 44100,
            AudioFormat.CHANNEL_OUT_STEREO, AudioFormat.ENCODING_PCM_16BIT,
            Math.max(minBuf, 16384), AudioTrack.MODE_STREAM);
        track.play();
        audioThread = new Thread(new Runnable() {
            public void run() {
                short[] buf = new short[2048];
                while (running) {
                    nativeAudio(buf);
                    if (track != null) track.write(buf, 0, buf.length);
                }
            }
        }, "opengswin-audio");
        audioThread.start();
    }

    private void renderLoop() {
        /* 与 iOS CADisplayLink 对齐：nanoTime 单调时钟 + 小数毫秒
           进位（同 iOS _dtCarryMs），帧节拍按截止时刻补睡剩余
           （旧实现工作后固定睡 16ms，实际帧率只有约 30-45fps，
           逐字成串蹦出、观感与 iOS 不一致）。 */
        long last = System.nanoTime();
        double dtCarryMs = 0;
        int lastGen = Integer.MIN_VALUE;
        Paint bmpPaint = new Paint();
        bmpPaint.setFilterBitmap(true);
        while (running) {
            long frameStart = System.nanoTime();
            double elapsedMs = (frameStart - last) / 1000000.0 + dtCarryMs;
            int dt;
            last = frameStart;
            if (elapsedMs > 100.0) {
                dt = 100;
                dtCarryMs = 0; /* 后台恢复不额外追赶，同 iOS */
            } else {
                dt = (int) Math.max(0, elapsedMs);
                dtCarryMs = elapsedMs - dt;
            }
            /* 系统菜单打开时暂停推进，同 iOS 折叠面板；旧实现菜单
               后文字照常逐字，用户调速度时正文已跑掉。 */
            if (!menuOpen) nativeUpdate(dt);
            int gen = nativeFrame(pixels);
            boolean dirty = gen != lastGen || menuOpen || gen == -1;
            lastGen = gen;
            if (dirty) {
                bitmap.setPixels(toInts(pixels), 0, W, 0, 0, W, H);
                Canvas c = view.getHolder().lockCanvas();
                if (c != null) {
                    computeDst();
                    c.drawColor(Color.BLACK);
                    c.drawBitmap(bitmap, null,
                        new RectF(dstX, dstY, dstX + dstW, dstY + dstH),
                        bmpPaint);
                    drawOverlay(c);
                    if (menuOpen) drawMenu(c);
                    else drawMenuButton(c);
                    view.getHolder().unlockCanvasAndPost(c);
                }
            }
            /* 补睡到 60Hz 截止时刻；工作已超时则不睡、下一帧 dt
               按墙钟补齐，逐字平均速度不丢。 */
            long remainNs = 16667000L - (System.nanoTime() - frameStart);
            if (remainNs > 0) {
                try {
                    Thread.sleep(remainNs / 1000000L,
                                 (int) (remainNs % 1000000L));
                } catch (InterruptedException ignored) {}
            }
        }
    }

    /* RGB565 short[] -> ARGB int[]（setPixels 无 short 版） */
    private int[] intPixels;
    private int[] toInts(short[] px) {
        if (intPixels == null) intPixels = new int[W * H];
        for (int i = 0; i < px.length; i++) {
            int v = px[i] & 0xffff;
            int r = (v >> 11) & 31, g = (v >> 5) & 63, b = v & 31;
            intPixels[i] = 0xff000000 | ((r << 3 | r >> 2) << 16)
                         | ((g << 2 | g >> 4) << 8) | (b << 3 | b >> 2);
        }
        return intPixels;
    }

    /* ---- 文字叠加 ---- */
    private String decode(byte[] raw, int enc) {
        String cs = enc == 1 ? "GBK" : enc == 2 ? "UTF-8" : "Shift_JIS";
        String s;
        try { s = new String(raw, Charset.forName(cs)); }
        catch (Exception e) { s = new String(raw); }
        if (enc == 1) s = s.replace("∮", "♪"); /* 汉化占位符还原 */
        return s.replaceAll("#[FBN DSMW]", "");
    }

    private byte[] hexDecode(String hex) {
        byte[] out = new byte[hex.length() / 2];
        for (int i = 0; i < out.length; i++)
            out[i] = (byte) Integer.parseInt(hex.substring(i * 2, i * 2 + 2), 16);
        return out;
    }

    private String wrap(String text) {
        StringBuilder out = new StringBuilder();
        int units = 0;
        String kinsoku = "、。・！？」』】）］｝，．：；…‥ーぁぃぅぇぉっゃゅょゎァィゥェォッャュョヮ";
        for (int i = 0; i < text.length(); i++) {
            char ch = text.charAt(i);
            if (ch == '\n') { out.append('\n'); units = 0; continue; }
            int w = (ch >= 0x1100 && ch != 0x2014) ? 2 : 1;
            if (units + w > 42 && kinsoku.indexOf(ch) < 0) {
                out.append('\n'); units = 0;
            }
            out.append(ch); units += w;
        }
        return out.toString();
    }

    private void drawOverlay(Canvas c) {
        String data = nativeOverlay();
        if (data == null || data.length() == 0) return;
        Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
        for (String line : data.split("\n")) {
            String[] f = line.split("\t", -1);
            if (f.length < 12) continue;
            String kind = f[0];
            int x = Integer.parseInt(f[1]), y = Integer.parseInt(f[2]);
            int w = Integer.parseInt(f[3]);
            int align = Integer.parseInt(f[4]);
            int alpha = Integer.parseInt(f[5]);
            int dim = Integer.parseInt(f[6]);
            long color = Long.parseLong(f[7], 16);
            int shown = Integer.parseInt(f[8]);
            int page = Integer.parseInt(f[9]);
            int enc = Integer.parseInt(f[10]);
            String text = decode(hexDecode(f[11]), enc);
            if (kind.equals("name")) text = "【" + text + "】";
            if (kind.equals("msg") || kind.equals("msg2")) {
                if (shown > text.length()) shown = text.length();
                if (page > shown) page = shown;
                text = wrap(text.substring(page, shown));
            } else if (kind.equals("backlog") || kind.equals("card")
                       || kind.equals("status")) {
                text = wrapLines(text, kind.equals("backlog") ? 42 : 60);
            }
            int r = (int) ((color >> 16) & 255) * dim / 1000;
            int g = (int) ((color >> 8) & 255) * dim / 1000;
            int b = (int) (color & 255) * dim / 1000;
            paint.setColor(Color.rgb(r, g, b));
            paint.setAlpha(Math.max(0, Math.min(255, alpha * 255 / 256)));
            float fontPx = (kind.equals("card") || kind.equals("status")
                            ? 18f : 24f) * scale;
            paint.setTextSize(fontPx);
            paint.setShadowLayer(2f * scale, 2f * scale, 2f * scale,
                                 Color.rgb(32, 32, 32));
            float lineH = 26f * scale;
            String[] lines = text.split("\n", -1);
            for (int i = 0; i < lines.length; i++) {
                float tx = dstX + x * scale;
                if (align == 1)
                    tx += (w * scale - paint.measureText(lines[i])) / 2f;
                /* 基线对齐原版行顶 y（字号24/行高26） */
                float ty = dstY + (y + 20) * scale + i * lineH;
                c.drawText(lines[i], tx, ty, paint);
            }
        }
    }

    private String wrapLines(String text, int maxUnits) {
        StringBuilder out = new StringBuilder();
        for (String part : text.split("\n", -1)) {
            int units = 0;
            for (int i = 0; i < part.length(); i++) {
                char ch = part.charAt(i);
                int w = (ch >= 0x1100 && ch != 0x2014) ? 2 : 1;
                if (units + w > maxUnits) { out.append('\n'); units = 0; }
                out.append(ch); units += w;
            }
            out.append('\n');
        }
        return out.toString().trim();
    }

    /* ---- 折叠菜单 ---- */
    private RectF menuButtonRect() {
        float s = 44f * getResources().getDisplayMetrics().density;
        return new RectF(dstX + 6, dstY + 6, dstX + 6 + s, dstY + 6 + s);
    }
    private void drawMenuButton(Canvas c) {
        if (nativeTopMenu(-1) != 0) return; /* 免遮顶部菜单 SAVE */
        Paint p = new Paint(Paint.ANTI_ALIAS_FLAG);
        RectF r = menuButtonRect();
        p.setColor(Color.argb(140, 20, 20, 40));
        c.drawRoundRect(r, 8, 8, p);
        p.setColor(Color.WHITE);
        p.setTextSize(r.height() * 0.55f);
        p.setTextAlign(Paint.Align.CENTER);
        c.drawText("≡", r.centerX(),
                   r.centerY() + r.height() * 0.2f, p);
    }
    private RectF menuPanelRect() {
        float w = Math.min(viewW * 0.72f, 460f * getResources()
                             .getDisplayMetrics().density);
        float itemH = 44f * getResources().getDisplayMetrics().density;
        float h = itemH * MENU_LABELS[menuLang].length + 16;
        if (h > viewH - 16) h = viewH - 16;
        return new RectF((viewW - w) / 2f, (viewH - h) / 2f,
                         (viewW + w) / 2f, (viewH + h) / 2f);
    }
    private void drawMenu(Canvas c) {
        Paint p = new Paint(Paint.ANTI_ALIAS_FLAG);
        RectF panel = menuPanelRect();
        p.setColor(Color.argb(235, 18, 18, 38));
        c.drawRoundRect(panel, 12, 12, p);
        p.setColor(Color.rgb(200, 170, 90));
        p.setStyle(Paint.Style.STROKE);
        c.drawRoundRect(panel, 12, 12, p);
        p.setStyle(Paint.Style.FILL);
        String[] state = nativeMenuState().split("\\|", -1);
        float itemH = (panel.height() - 16) / MENU_LABELS[menuLang].length;
        p.setTextSize(Math.min(20f * getResources().getDisplayMetrics().density,
                               itemH * 0.55f));
        for (int i = 0; i < MENU_LABELS[menuLang].length; i++) {
            String label = MENU_LABELS[menuLang][i];
            if (i == 14) label += ": " + LANG_NAMES[menuLang];
            if (i == 15) label += ": " + (menuLang == 2
                ? (longPressCancel ? "On" : "Off")
                : menuLang == 1
                ? (longPressCancel ? "オン" : "オフ")
                : (longPressCancel ? "开" : "关"));
            if (state.length >= 6) {
                if (i == 0) label += "：" + state[0];
                else if (i == 1) label += "：" + state[1];
                else if (i == 2) label += "：" + state[2];
                else if (i == 3) label += "：" + state[3];
                else if (i == 4 || i == 5) {
                    boolean on = "1".equals(state[i]);
                    label += ": " + (menuLang == 2 ? (on ? "On" : "Off")
                        : menuLang == 1 ? (on ? "オン" : "オフ")
                        : (on ? "开" : "关"));
                }
            }
            p.setColor(Color.WHITE);
            c.drawText(label, panel.left + 24,
                       panel.top + 8 + itemH * i + itemH * 0.68f, p);
        }
    }
    private boolean menuTap(float x, float y) {
        RectF panel = menuPanelRect();
        if (!panel.contains(x, y)) { menuOpen = false; return true; }
        float itemH = (panel.height() - 16) / MENU_LABELS[menuLang].length;
        int idx = (int) ((y - panel.top - 8) / itemH);
        if (idx < 0 || idx >= MENU_LABELS[menuLang].length) return true;
        if (idx == MENU_LABELS[menuLang].length - 1) menuOpen = false;
        else if (idx == 14) { /* 菜单语言：Java 侧切换存 cfg */
            menuLang = (menuLang + 1) % 3;
            saveShellCfg();
        } else if (idx == 15) { /* 长按返回上级开关 */
            longPressCancel = !longPressCancel;
            saveShellCfg();
        } else {
            nativeMenu(idx);
            if (idx >= 6) menuOpen = false; /* 系统画面/列表关面板 */
        }
        return true;
    }

    /* ---- 触摸（与 iOS 同映射） ---- */
    private int logicalX(float x) { return (int) ((x - dstX) / scale); }
    private int logicalY(float y) { return (int) ((y - dstY) / scale); }
    private int clampX(int v) { return Math.max(0, Math.min(W - 1, v)); }
    private int clampY(int v) { return Math.max(0, Math.min(H - 1, v)); }

    @Override public boolean onTouchEvent(MotionEvent ev) {
        float x = ev.getX(), y = ev.getY();
        switch (ev.getActionMasked()) {
        case MotionEvent.ACTION_DOWN:
            if (menuOpen) {
                /* 鉴赏行按下先记时，抬手判短按进/长按强制全解锁 */
                RectF panel = menuPanelRect();
                float itemH = (panel.height() - 16)
                    / MENU_LABELS[menuLang].length;
                int idx = panel.contains(x, y)
                    ? (int) ((y - panel.top - 8) / itemH) : -1;
                if (idx == 12) {
                    menuDownIdx = idx;
                    menuDownMs = System.currentTimeMillis();
                    return true;
                }
                menuTap(x, y); return true;
            }
            if (nativeTopMenu(-1) == 0 &&
                menuButtonRect().contains(x, y)) { menuOpen = true; return true; }
            if (logicalX(x) < 0 || logicalX(x) >= W ||
                logicalY(y) < 0 || logicalY(y) >= H) {
                gestureActive = false; /* 黑边按下不进引擎（同 iOS） */
                return true;
            }
            gestureActive = true;
            downX = x; downY = y;
            downMs = System.currentTimeMillis();
            maxPointers = 1;
            nativeHover(logicalX(x), logicalY(y));
            nativePress(logicalX(x), logicalY(y));
            return true;
        case MotionEvent.ACTION_POINTER_DOWN:
            maxPointers = Math.max(maxPointers, ev.getPointerCount());
            return true;
        case MotionEvent.ACTION_MOVE:
            if (gestureActive && !menuOpen)
                /* 钳制到画面内：滑出黑边不杀滚动条/滑杆拖动 */
                nativeHover(clampX(logicalX(x)), clampY(logicalY(y)));
            return true;
        case MotionEvent.ACTION_UP: {
            if (menuOpen && menuDownIdx == 12) {
                long dur = System.currentTimeMillis() - menuDownMs;
                menuDownIdx = -1;
                menuOpen = false;
                nativeMenu(dur >= 600 ? 15 : 12); /* 长按强制全解锁 */
                return true;
            }
            if (!gestureActive) return true;
            gestureActive = false;
            /* backlog 滚动条/滑杆拖动中抬手只结束拖动，不结算
               下滑/点按（拖拇指到最新松手会误退 backlog） */
            boolean wasDragging = (nativeState() & 16) != 0;
            nativeRelease();
            if (wasDragging) return true;
            int lx = logicalX(x), ly = logicalY(y);
            float dx = (x - downX) / scale, dy = (y - downY) / scale;
            long dur = System.currentTimeMillis() - downMs;
            boolean inside = lx >= 0 && lx < W && ly >= 0 && ly < H;
            /* 滑出黑边松手：下滑/长按仍结算（钳制坐标），点按不结算 */
            int cx = clampX(lx), cy = clampY(ly);
            if (maxPointers >= 2)
                nativeCancel(cx, cy);            /* 双指=取消 */
            else if (dur >= 450 && Math.abs(dx) < 40 &&
                     Math.abs(dy) < 40) {
                /* 长按=取消；开关关时不返回，backlog 长按回跳保留 */
                if (longPressCancel || (nativeState() & 32) != 0)
                    nativeCancel(cx, cy);
            }
            else if (dy > 40 && logicalY(downY) <= 48 &&
                     nativeTopMenu(1) != 0)
                ; /* 顶部下拉调出原版顶部菜单，不推进 */
            else if (dy < -40 && nativeTopMenu(-1) != 0)
                nativeTopMenu(0); /* 上滑隐藏顶部菜单 */
            else if (dy < -40) nativeWheel(-1, cx, cy); /* 上滑回想 */
            else if (dy > 40) nativeWheel(1, cx, cy);   /* 下滑推进/backlog退出 */
            else if (inside && Math.abs(dx) < 40 && dur < 450)
                nativeTap(lx, ly);               /* 点按确认/点空白退backlog */
            return true;
        }
        case MotionEvent.ACTION_CANCEL:
            gestureActive = false;
            nativeRelease();
            return true;
        default:
            return super.onTouchEvent(ev);
        }
    }

    @Override public boolean onKeyDown(int code, KeyEvent ev) {
        if (code == KeyEvent.KEYCODE_BACK) {
            if (menuOpen) { menuOpen = false; return true; }
            if ((nativeState() & 2) != 0) { finish(); return true; }
            nativeCancel(W / 2, H / 2);
            return true;
        }
        if (code == KeyEvent.KEYCODE_MENU) { menuOpen = !menuOpen; return true; }
        return super.onKeyDown(code, ev);
    }

    @Override public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (hasFocus && Build.VERSION.SDK_INT >= 19) {
            getWindow().getDecorView().setSystemUiVisibility(
                View.SYSTEM_UI_FLAG_FULLSCREEN
                | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION
                | View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY);
        }
    }
}
