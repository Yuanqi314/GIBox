package com.gibox.tool;

import android.app.Activity;
import android.graphics.Insets;
import android.util.Log;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.View;
import android.view.Window;
import android.view.WindowInsets;
import java.lang.reflect.InvocationHandler;
import java.lang.reflect.InvocationTargetException;
import java.lang.reflect.Method;
import java.lang.reflect.Proxy;
import java.util.function.Consumer;

/** Observes input in the game window and owns gestures that begin within a drawn INI menu. */
final class GameInput implements InvocationHandler {
    // Publish the startup setting to the window thread. Resolve the optional UI only
    // on the first volume-up press, even when the game resumes before Loader finishes.
    private static volatile String menuApk;
    static void configureMenu(String pkg, String apk) {
        menuApk = Control.load(pkg).optBoolean("gameMenu", false) ? apk : null;
    }

    private final Activity activity;
    private Consumer<Boolean> menu;

    @SuppressWarnings("unchecked")
    private boolean menuKey(KeyEvent key) {
        int code = key.getKeyCode();
        if (code != KeyEvent.KEYCODE_VOLUME_UP && code != KeyEvent.KEYCODE_VOLUME_DOWN) return false;
        // Own both edges so a release cannot change the system volume or trigger an INI key.
        if (key.getAction() != KeyEvent.ACTION_DOWN || key.getRepeatCount() != 0) return true;
        boolean show = code == KeyEvent.KEYCODE_VOLUME_UP;
        try {
            if (show && menu == null && !activity.isFinishing()) {
                menu = (Consumer<Boolean>) Class.forName("com.gibox.tool.GameMenu")
                        .getMethod("install", Activity.class, String.class).invoke(null, activity, menuApk);
            }
            if (menu != null) menu.accept(show);
        } catch (ReflectiveOperationException | RuntimeException | LinkageError error) {
            Log.e("GIBox", "游戏内模组管理加载失败", error);
        }
        return true;
    }

    private final Window.Callback delegate;
    private final View decor;
    private final int[] origin = new int[2];
    private int touch = -1;
    private int mouseButtons;
    private int sentButtons;
    private boolean touchOwned;
    private boolean mouseOwned;

    private GameInput(Activity activity, Window.Callback delegate, View decor) {
        this.activity = activity;
        this.delegate = delegate;
        this.decor = decor;
    }

    static void install(Activity activity) {
        try {
            attach(activity);
        } catch (RuntimeException | LinkageError error) {
            Log.e("GIBox", "无法连接游戏窗口输入", error);
        }
    }

    private static void attach(Activity activity) {
        Window window = activity.getWindow();
        if (window == null) return;
        Window.Callback original = window.getCallback();
        if (original == null || (Proxy.isProxyClass(original.getClass())
                && Proxy.getInvocationHandler(original) instanceof GameInput)) return;
        View decor = window.getDecorView();
        GameInput input = new GameInput(activity, original, decor);
        window.setCallback((Window.Callback) Proxy.newProxyInstance(Window.Callback.class.getClassLoader(),
                new Class<?>[]{Window.Callback.class}, input));
        if (NativeBridge.inputReady()) NativeBridge.inputReset();
        decor.addOnLayoutChangeListener((view, l, t, r, b, ol, ot, or, ob) -> input.measure());
        input.measure();
    }

    private void measure() {
        if (NativeBridge.inputReady()) {
            WindowInsets windowInsets = decor.getRootWindowInsets();
            Insets safe = windowInsets == null ? Insets.NONE :
                    windowInsets.getInsets(WindowInsets.Type.systemBars() | WindowInsets.Type.displayCutout());
            NativeBridge.inputWindow(decor.getWidth(), decor.getHeight(),
                    decor.getResources().getDisplayMetrics().densityDpi, safe.left, safe.top, safe.right, safe.bottom);
        }
    }

    @Override public Object invoke(Object proxy, Method method, Object[] args) throws Throwable {
        if (menuApk != null && method.getName().equals("dispatchKeyEvent") && menuKey((KeyEvent) args[0])) return true;
        if (NativeBridge.inputReady()) {
            switch (method.getName()) {
                case "dispatchKeyEvent":
                    KeyEvent key = (KeyEvent) args[0];
                    if (key.getAction() == KeyEvent.ACTION_DOWN || key.getAction() == KeyEvent.ACTION_UP) {
                        measure();
                        int code = virtualKey(key.getKeyCode());
                        if (code != 0) NativeBridge.inputKey(code, key.getAction() == KeyEvent.ACTION_DOWN);
                    }
                    break;
                case "dispatchTouchEvent":
                case "dispatchGenericMotionEvent":
                    if (motion((MotionEvent) args[0])) return true;
                    break;
                case "onWindowFocusChanged":
                    if (Boolean.TRUE.equals(args[0])) measure();
                    else {
                        touch = -1;
                        touchOwned = mouseOwned = false;
                        mouseButtons = sentButtons = 0;
                        NativeBridge.inputReset();
                    }
                    break;
                default:
                    break;
            }
        }
        try {
            return method.invoke(delegate, args);
        } catch (InvocationTargetException error) {
            throw error.getCause();
        }
    }

    private boolean position(MotionEvent event, int index, boolean mouse, boolean visible, boolean requireHit) {
        measure();
        decor.getLocationOnScreen(origin);
        // Indexed raw coordinates are unavailable before API 29. Other pointers share the same window translation.
        float sx = event.getRawX() + event.getX(index) - event.getX();
        float sy = event.getRawY() + event.getY(index) - event.getY();
        return NativeBridge.inputMotion(sx, sy, sx - origin[0], sy - origin[1], mouse, visible, requireHit);
    }

    private void buttonState() {
        int combined = mouseButtons;
        if (touchOwned && touch != -1) combined |= MotionEvent.BUTTON_PRIMARY;
        int changes = combined ^ sentButtons;
        if ((changes & MotionEvent.BUTTON_PRIMARY) != 0) NativeBridge.inputKey(1, (combined & MotionEvent.BUTTON_PRIMARY) != 0);
        if ((changes & MotionEvent.BUTTON_SECONDARY) != 0) NativeBridge.inputKey(2, (combined & MotionEvent.BUTTON_SECONDARY) != 0);
        if ((changes & MotionEvent.BUTTON_TERTIARY) != 0) NativeBridge.inputKey(4, (combined & MotionEvent.BUTTON_TERTIARY) != 0);
        if ((changes & MotionEvent.BUTTON_BACK) != 0) NativeBridge.inputKey(5, (combined & MotionEvent.BUTTON_BACK) != 0);
        if ((changes & MotionEvent.BUTTON_FORWARD) != 0) NativeBridge.inputKey(6, (combined & MotionEvent.BUTTON_FORWARD) != 0);
        sentButtons = combined;
    }

    private boolean motion(MotionEvent event) {
        int action = event.getActionMasked();
        if (event.isFromSource(InputDevice.SOURCE_MOUSE)) {
            boolean visible = !decor.hasPointerCapture() && action != MotionEvent.ACTION_HOVER_EXIT;
            boolean inside = position(event, 0, true, visible, false);
            int pressed = action == MotionEvent.ACTION_CANCEL || action == MotionEvent.ACTION_UP ? 0 : event.getButtonState();
            if (action == MotionEvent.ACTION_DOWN && pressed == 0) pressed = MotionEvent.BUTTON_PRIMARY;
            boolean owned = mouseButtons != 0 ? mouseOwned : visible && inside && pressed != 0;
            mouseButtons = pressed;
            mouseOwned = owned && pressed != 0;
            buttonState();
            return owned;
        }
        if (!event.isFromSource(InputDevice.SOURCE_TOUCHSCREEN)) return false;
        if (action == MotionEvent.ACTION_DOWN) {
            touch = event.getPointerId(0);
            touchOwned = position(event, 0, false, false, true);
        } else if (touchOwned) {
            int pointer = event.findPointerIndex(touch);
            if (pointer >= 0) position(event, pointer, false, false, false);
        }
        boolean owned = touchOwned;
        if (action == MotionEvent.ACTION_UP || action == MotionEvent.ACTION_CANCEL) {
            touch = -1;
            touchOwned = false;
        } else if (action == MotionEvent.ACTION_POINTER_UP && event.getPointerId(event.getActionIndex()) == touch) {
            touch = -1;
        }
        buttonState();
        return owned;
    }

    static int virtualKey(int code) {
        if (code >= KeyEvent.KEYCODE_A && code <= KeyEvent.KEYCODE_Z) return 65 + code - KeyEvent.KEYCODE_A;
        if (code >= KeyEvent.KEYCODE_0 && code <= KeyEvent.KEYCODE_9) return 48 + code - KeyEvent.KEYCODE_0;
        if (code >= KeyEvent.KEYCODE_F1 && code <= KeyEvent.KEYCODE_F12) return 112 + code - KeyEvent.KEYCODE_F1;
        if (code >= KeyEvent.KEYCODE_NUMPAD_0 && code <= KeyEvent.KEYCODE_NUMPAD_9) return 96 + code - KeyEvent.KEYCODE_NUMPAD_0;
        switch (code) {
            case KeyEvent.KEYCODE_DEL: return 8;
            case KeyEvent.KEYCODE_TAB: return 9;
            case KeyEvent.KEYCODE_ENTER:
            case KeyEvent.KEYCODE_NUMPAD_ENTER: return 13;
            case KeyEvent.KEYCODE_BREAK: return 19;
            case KeyEvent.KEYCODE_CAPS_LOCK: return 20;
            case KeyEvent.KEYCODE_ESCAPE: return 27;
            case KeyEvent.KEYCODE_SPACE: return 32;
            case KeyEvent.KEYCODE_PAGE_UP: return 33;
            case KeyEvent.KEYCODE_PAGE_DOWN: return 34;
            case KeyEvent.KEYCODE_MOVE_END: return 35;
            case KeyEvent.KEYCODE_MOVE_HOME: return 36;
            case KeyEvent.KEYCODE_DPAD_LEFT: return 37;
            case KeyEvent.KEYCODE_DPAD_UP: return 38;
            case KeyEvent.KEYCODE_DPAD_RIGHT: return 39;
            case KeyEvent.KEYCODE_DPAD_DOWN: return 40;
            case KeyEvent.KEYCODE_SYSRQ: return 44;
            case KeyEvent.KEYCODE_INSERT: return 45;
            case KeyEvent.KEYCODE_FORWARD_DEL: return 46;
            case KeyEvent.KEYCODE_META_LEFT: return 91;
            case KeyEvent.KEYCODE_META_RIGHT: return 92;
            case KeyEvent.KEYCODE_MENU: return 93;
            case KeyEvent.KEYCODE_NUMPAD_MULTIPLY: return 106;
            case KeyEvent.KEYCODE_NUMPAD_ADD: return 107;
            case KeyEvent.KEYCODE_NUMPAD_COMMA: return 108;
            case KeyEvent.KEYCODE_NUMPAD_SUBTRACT: return 109;
            case KeyEvent.KEYCODE_NUMPAD_DOT: return 110;
            case KeyEvent.KEYCODE_NUMPAD_DIVIDE: return 111;
            case KeyEvent.KEYCODE_NUM_LOCK: return 144;
            case KeyEvent.KEYCODE_SCROLL_LOCK: return 145;
            case KeyEvent.KEYCODE_SHIFT_LEFT: return 160;
            case KeyEvent.KEYCODE_SHIFT_RIGHT: return 161;
            case KeyEvent.KEYCODE_CTRL_LEFT: return 162;
            case KeyEvent.KEYCODE_CTRL_RIGHT: return 163;
            case KeyEvent.KEYCODE_ALT_LEFT: return 164;
            case KeyEvent.KEYCODE_ALT_RIGHT: return 165;
            case KeyEvent.KEYCODE_SEMICOLON: return 186;
            case KeyEvent.KEYCODE_EQUALS: return 187;
            case KeyEvent.KEYCODE_COMMA: return 188;
            case KeyEvent.KEYCODE_MINUS: return 189;
            case KeyEvent.KEYCODE_PERIOD: return 190;
            case KeyEvent.KEYCODE_SLASH: return 191;
            case KeyEvent.KEYCODE_GRAVE: return 192;
            case KeyEvent.KEYCODE_LEFT_BRACKET: return 219;
            case KeyEvent.KEYCODE_BACKSLASH: return 220;
            case KeyEvent.KEYCODE_RIGHT_BRACKET: return 221;
            case KeyEvent.KEYCODE_APOSTROPHE: return 222;
            default: return 0;
        }
    }
}
