package dev.servicemode.aosp;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.ClipData;
import android.content.ClipboardManager;
import android.content.Context;
import android.graphics.Insets;
import android.graphics.Typeface;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;
import android.text.Editable;
import android.text.TextWatcher;
import android.window.OnBackInvokedCallback;
import android.window.OnBackInvokedDispatcher;
import android.view.KeyEvent;
import android.view.Menu;
import android.view.View;
import android.view.ViewGroup;
import android.view.Window;
import android.view.WindowInsets;
import android.view.WindowManager;
import android.view.inputmethod.EditorInfo;
import android.widget.ArrayAdapter;
import android.widget.Button;
import android.widget.CheckBox;
import android.widget.EditText;
import android.widget.LinearLayout;
import android.widget.ListView;
import android.widget.PopupMenu;
import android.widget.ScrollView;
import android.widget.TextView;
import android.widget.Toast;

import dev.servicemode.protocol.DisplayDecoder;
import dev.servicemode.protocol.SamsungOemFrameEncoder;
import dev.servicemode.protocol.ServiceModeMenuParser;
import dev.servicemode.transport.ModuleSocketTransport;
import dev.servicemode.transport.ServiceModeTransport;

import java.io.IOException;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.Locale;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

/**
 * Original Samsung ServiceMode-style dark monospace client.
 * - Top-right 3-dot overflow menu: END, Back, Key Input, Select, Help.
 * - Tap selectable menu rows directly ([1], [A], 1., [*], [#]).
 * - Key Input supports literal keys/strings and ASCII/hex codes (for AP/NET1/NET2).
 * - Targets unmodified LineageOS via ModuleSocket (/dev/servicemode_bridge/sock).
 * - Zero Jetpack Compose, zero libsu, zero INTERNET permission.
 */
public final class ServiceModeActivity extends Activity {
    private static final int MENU_END = 1;
    private static final int MENU_BACK = 2;
    private static final int MENU_KEY_INPUT = 3;
    private static final int MENU_SELECT = 4;
    private static final int MENU_HELP = 5;
    private static final String APP_VERSION = "0.2.0";
    private static final long AUTO_REFRESH_INTERVAL_MS = ServiceModeMenuParser.REFRESH_DELAY_NORMAL_MS;
    private static final long BACKGROUND_CLOSE_DELAY_MS = 5_000L;

    private static final class RowItem {
        final String text;
        final Character key;
        RowItem(String text, Character key) {
            this.text = text;
            this.key = key;
        }
        @Override
        public String toString() { return text; }
    }

    private static final class DecodedScreen {
        final List<RowItem> items;
        final boolean isAsciiInput;
        final boolean isEndScreen;
        final boolean isLiveStatus;
        DecodedScreen(List<RowItem> items,
                      boolean isAsciiInput, boolean isEndScreen, boolean isLiveStatus) {
            this.items = items;
            this.isAsciiInput = isAsciiInput;
            this.isEndScreen = isEndScreen;
            this.isLiveStatus = isLiveStatus;
        }
    }

    private final ExecutorService executor = Executors.newSingleThreadExecutor();
    private final Handler mainHandler = new Handler(Looper.getMainLooper());
    private final DisplayDecoder decoder = new DisplayDecoder();
    private final List<RowItem> rowItems = new ArrayList<>();
    private boolean currentScreenIsAsciiInput = false;
    private boolean currentScreenIsLiveStatus = false;
    private volatile boolean refreshPaused = false;
    private volatile boolean isActivityResumed = false;
    private Object backCallback = null;
    private boolean backCallbackRegistered = false;

    private ModuleSocketTransport moduleTransport;
    private volatile ServiceModeTransport activeTransport;
    private volatile ServiceModeTransport.ProbeResult lastProbe;
    private ServiceModeTransport.ProbeResult lastModuleProbe;

    private volatile int activeSlot = 0;
    private volatile int activeModeType = SamsungOemFrameEncoder.VERIFIED_SERVICE_MODE_TYPE;
    private volatile int activeSubType = SamsungOemFrameEncoder.VERIFIED_SERVICE_MODE_SUB_TYPE;
    private volatile int probeSeq = 0;
    private volatile int sessionSeq = 0;
    private volatile boolean openInFlight = false;
    private volatile byte[] lastDisplayedFrame = null;
    private final List<String> menuStack = new ArrayList<>();  // index 0 = root main menu
    private int executorOpenSlot = -1;  // Touched only on the single-threaded executor.
    private int selectedRowIndex = -1;
    private volatile boolean sessionOpen = false;
    private volatile boolean autoClosedInBackground = false;
    private volatile boolean destroyed = false;
    private boolean autoRefreshEnabled = false;
    private volatile boolean refreshInFlight = false;
    private volatile boolean keyInFlight = false;
    private final Runnable backgroundCloseRunnable = () -> {
        if (!isActivityResumed && sessionOpen && !destroyed) {
            autoClosedInBackground = true;
            endSession(true);
        }
    };
    private final Runnable idleDrainRunnable = new Runnable() {
        @Override
        public void run() {
            if (!isActivityResumed || !sessionOpen || activeTransport == null) {
                return;
            }
            if (!autoRefreshEnabled) {
                final ServiceModeTransport t = activeTransport;
                executor.execute(t::drainIndications);
            }
            mainHandler.postDelayed(this, AUTO_REFRESH_INTERVAL_MS);
        }
    };
    private final Runnable autoRefreshRunnable = new Runnable() {
        @Override
        public void run() {
            if (!autoRefreshEnabled || !sessionOpen || activeTransport == null) {
                return;
            }
            if (!refreshInFlight) {
                refreshInFlight = true;
                final ServiceModeTransport t = activeTransport;
                final int slot = activeSlot;
                final int modeType = activeModeType;
                executor.execute(() -> {
                    try {
                        byte[] display = refreshWithRetry(t, slot, modeType, 2);
                        DisplayDecoder.Result res = decodeDisplay(display);
                        if (res != null && !ServiceModeMenuParser.isEchoOrEmpty(res, null)) {
                            final byte[] finalDisplay = display;
                            final DecodedScreen screen = buildDecodedScreen(res);
                            runOnUiThread(() -> {
                                if (sessionOpen && slot == activeSlot) {
                                    lastDisplayedFrame = finalDisplay;
                                    applyDecodedScreen(screen, true);
                                }
                            });
                        }
                    } catch (IOException e) {
                        final String msg = e.getMessage() == null ? "connection lost" : e.getMessage();
                        if (executorOpenSlot == slot) {
                            t.closeSession(slot);
                            executorOpenSlot = -1;
                        }
                        runOnUiThread(() -> {
                            if (!sessionOpen || slot != activeSlot) return;
                            markSessionInterrupted(msg);
                        });
                    } finally {
                        refreshInFlight = false;
                    }
                });
            }
            mainHandler.postDelayed(this, AUTO_REFRESH_INTERVAL_MS);
        }
    };
    private Button btnOverflow;
    private TextView tvBadge;
    private TextView tvInputHint;
    private View statusScroll;
    private TextView tvStatusCard;
    private ArrayAdapter<RowItem> adapter;

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        setContentView(R.layout.activity_service_mode);

        moduleTransport = new ModuleSocketTransport();
        moduleTransport.setUnsolicitedListener((slot, payload) -> {
            if (slot != activeSlot || !sessionOpen || !isActivityResumed || refreshPaused) return;
            DisplayDecoder.Result res = decodeDisplay(payload);
            if (res != null && !ServiceModeMenuParser.isEchoOrEmpty(res, null)) {
                final byte[] finalPayload = payload;
                final DecodedScreen screen = buildDecodedScreen(res);
                runOnUiThread(() -> {
                    if (sessionOpen && isActivityResumed && !refreshPaused && slot == activeSlot) {
                        lastDisplayedFrame = finalPayload;
                        applyDecodedScreen(screen, true);
                    }
                });
            }
        });
        btnOverflow = findViewById(R.id.btnOverflow);
        tvBadge = findViewById(R.id.tvBadge);
        tvInputHint = findViewById(R.id.tvInputHint);
        statusScroll = findViewById(R.id.statusScroll);
        tvStatusCard = findViewById(R.id.tvStatusCard);
        ListView listRows = findViewById(R.id.listRows);
        applyWindowInsets(findViewById(R.id.rootLayout), findViewById(R.id.topBar), listRows);

        adapter = new ArrayAdapter<RowItem>(this, android.R.layout.simple_list_item_1, rowItems) {
            @Override
            public View getView(int position, View convertView, ViewGroup parent) {
                TextView tv = (TextView) super.getView(position, convertView, parent);
                RowItem item = rowItems.get(position);
                Character key = item.key;
                boolean isSelected = (position == selectedRowIndex);

                if (convertView == null) {
                    tv.setTypeface(Typeface.MONOSPACE);
                    tv.setTextSize(13f);
                }
                tv.setPadding(18, key != null ? 18 : 8, 18, key != null ? 18 : 8);
                if (key != null) {
                    tv.setTextColor(getColor(isSelected
                            ? R.color.sm_row_selected_text : R.color.sm_row_selectable_text));
                    tv.setBackgroundColor(getColor(isSelected
                            ? R.color.sm_row_selected_bg : R.color.sm_row_selectable_bg));
                } else {
                    tv.setTextColor(getColor(R.color.sm_row_text));
                    tv.setBackgroundColor(getColor(R.color.sm_row_bg));
                }
                return tv;
            }
        };
        listRows.setAdapter(adapter);

        listRows.setOnItemClickListener((parent, view, position, id) -> {
            if (keyInFlight) return;  // Ignore row taps while a key/refresh cycle is in flight.
            if (position < 0 || position >= rowItems.size()) return;
            selectedRowIndex = position;
            adapter.notifyDataSetChanged();
            Character key = rowItems.get(position).key;
            if (key != null) {
                sendKeyInput(String.valueOf(key));
            }
        });
        listRows.setOnItemLongClickListener((parent, view, position, id) -> {
            if (position < 0 || position >= rowItems.size()) return false;
            copyText("ServiceMode Row", rowItems.get(position).text);
            return true;
        });

        btnOverflow.setOnClickListener(this::showOverflowMenu);
        tvBadge.setOnClickListener(v -> toggleLiveRefreshPause());
        tvBadge.setOnLongClickListener(v -> {
            showDiagnosticsDialog();
            return true;
        });
        tvInputHint.setOnClickListener(v -> showKeyInputDialog());
        tvStatusCard.setOnClickListener(v -> {
            if (sessionOpen && rowItems.isEmpty() && activeTransport != null) {
                final ServiceModeTransport t = activeTransport;
                final int slot = activeSlot;
                final int modeType = activeModeType;
                executor.execute(() -> {
                    try {
                        byte[] display = refreshWithRetry(t, slot, modeType, 2);
                        DisplayDecoder.Result res = decodeDisplay(display);
                        if (res != null && !ServiceModeMenuParser.isEchoOrEmpty(res, null)) {
                            final byte[] finalDisplay = display;
                            final DecodedScreen screen = buildDecodedScreen(res);
                            runOnUiThread(() -> {
                                if (sessionOpen && slot == activeSlot && screen != null) {
                                    lastDisplayedFrame = finalDisplay;
                                    applyDecodedScreen(screen, true);
                                }
                            });
                        }
                    } catch (IOException e) {
                        final String msg = e.getMessage() == null ? "connection lost" : e.getMessage();
                        if (executorOpenSlot == slot) {
                            t.closeSession(slot);
                            executorOpenSlot = -1;
                        }
                        runOnUiThread(() -> {
                            if (!sessionOpen || slot != activeSlot) return;
                            markSessionInterrupted(msg);
                        });
                    }
                });
            } else if (!sessionOpen && activeTransport != null && lastProbe != null
                    && lastProbe.rawJson.contains("\"liveSupported\":true")) {
                int target = (activeSlot == 1 && "exynos".equalsIgnoreCase(lastProbe.chipset))
                        ? 0 : activeSlot;
                selectSlot(target);
            } else if (!sessionOpen) {
                runProbeAndRefresh();
            }
        });

        runProbeAndRefresh();
    }

    @Override
    protected void onResume() {
        super.onResume();
        isActivityResumed = true;
        mainHandler.removeCallbacks(backgroundCloseRunnable);
        if (autoClosedInBackground && !sessionOpen && !destroyed) {
            autoClosedInBackground = false;
            if (activeTransport != null && lastProbe != null
                    && lastProbe.rawJson.contains("\"liveSupported\":true")) {
                selectSlot(activeSlot);
            } else {
                runProbeAndRefresh();
            }
            return;
        }
        autoClosedInBackground = false;
        if (sessionOpen && currentScreenIsLiveStatus && !refreshPaused) {
            setAutoRefreshActive(true);
        }
        mainHandler.removeCallbacks(idleDrainRunnable);
        if (sessionOpen && activeTransport != null) {
            mainHandler.postDelayed(idleDrainRunnable, AUTO_REFRESH_INTERVAL_MS);
        }
        syncBackCallback();
    }

    @Override
    protected void onPause() {
        isActivityResumed = false;
        mainHandler.removeCallbacks(idleDrainRunnable);
        mainHandler.removeCallbacks(backgroundCloseRunnable);
        if (sessionOpen && activeTransport != null) {
            mainHandler.postDelayed(backgroundCloseRunnable, BACKGROUND_CLOSE_DELAY_MS);
        }
        stopAutoRefresh();
        super.onPause();
    }

    @Override
    @SuppressWarnings("deprecation")
    public void onBackPressed() {
        if (sessionOpen && activeTransport != null) {
            goBack(false);
            return;
        }
        super.onBackPressed();
    }

    @Override
    protected void onDestroy() {
        destroyed = true;
        ++probeSeq;
        mainHandler.removeCallbacks(backgroundCloseRunnable);
        mainHandler.removeCallbacks(idleDrainRunnable);
        unregisterBackCallback();
        stopAutoRefresh();
        if (sessionOpen && activeTransport != null) {
            final ServiceModeTransport t = activeTransport;
            final int slot = activeSlot;
            sessionOpen = false;
            new Thread(() -> t.closeSession(slot), "sm-close").start();
        } else if (moduleTransport != null) {
            final ModuleSocketTransport mt = moduleTransport;
            new Thread(mt::disconnect, "sm-disconnect").start();
        }
        executor.shutdownNow();
        super.onDestroy();
    }

    private void showOverflowMenu(View anchor) {
        PopupMenu menu = new PopupMenu(this, anchor);
        Menu m = menu.getMenu();
        // Exact original Samsung ServiceMode overflow menu order
        m.add(0, MENU_END, 1, "END");
        m.add(0, MENU_BACK, 2, "Back");
        m.add(0, MENU_KEY_INPUT, 3, "Key Input");
        m.add(0, MENU_SELECT, 4, "Select");
        m.add(0, MENU_HELP, 5, "Help");
        menu.setOnMenuItemClickListener(item -> {
            switch (item.getItemId()) {
                case MENU_END:
                    endSession();
                    return true;
                case MENU_BACK:
                    goBack(true);
                    return true;
                case MENU_KEY_INPUT:
                    showKeyInputDialog();
                    return true;
                case MENU_SELECT:
                    handleSelectAction();
                    return true;
                case MENU_HELP:
                    showHelpDialog();
                    return true;
                default:
                    return false;
            }
        });
        menu.show();
    }

    private void handleSelectAction() {
        if (selectedRowIndex >= 0 && selectedRowIndex < rowItems.size()) {
            Character key = rowItems.get(selectedRowIndex).key;
            if (key != null) {
                sendKeyInput(String.valueOf(key));
                return;
            }
        }
        showSelectRowDialog();
    }

    private void showSelectRowDialog() {
        LinearLayout container = new LinearLayout(this);
        container.setOrientation(LinearLayout.VERTICAL);
        container.setPadding(48, 16, 48, 8);

        EditText input = new EditText(this);
        input.setSingleLine(true);
        input.setImeOptions(EditorInfo.IME_ACTION_DONE);
        container.addView(input);

        AlertDialog dialog = new AlertDialog.Builder(this)
                .setTitle("Select Row")
                .setView(container)
                .setPositiveButton("OK", (d, w) -> {
                    String raw = input.getText().toString().trim();
                    if (raw.isEmpty()) {
                        toast("Wrong value. Enter the row");
                        return;
                    }
                    // Matches Samsung ModemServiceMode ServiceModeApp$6.onClick(): sends charAt(0).
                    sendKeyInput(String.valueOf(raw.charAt(0)), false);
                })
                .setNegativeButton("CANCEL", null)
                .create();
        input.setOnEditorActionListener((v, actionId, event) -> {
            if (actionId == EditorInfo.IME_ACTION_DONE
                    || (event != null && event.getKeyCode() == KeyEvent.KEYCODE_ENTER
                        && event.getAction() == KeyEvent.ACTION_DOWN)) {
                dialog.getButton(AlertDialog.BUTTON_POSITIVE).performClick();
                return true;
            }
            return false;
        });
        Window win = dialog.getWindow();
        if (win != null) {
            win.setSoftInputMode(WindowManager.LayoutParams.SOFT_INPUT_STATE_VISIBLE);
        }
        dialog.show();
        input.requestFocus();
    }

    private void applyWindowInsets(View root, View topBar, View listRows) {
        if (Build.VERSION.SDK_INT >= 30) {
            final int topPadLeft = topBar.getPaddingLeft();
            final int topPadTop = topBar.getPaddingTop();
            final int topPadRight = topBar.getPaddingRight();
            final int topPadBottom = topBar.getPaddingBottom();
            final int listPadLeft = listRows.getPaddingLeft();
            final int listPadTop = listRows.getPaddingTop();
            final int listPadRight = listRows.getPaddingRight();
            final int listPadBottom = listRows.getPaddingBottom();
            final int hintPadLeft = tvInputHint.getPaddingLeft();
            final int hintPadTop = tvInputHint.getPaddingTop();
            final int hintPadRight = tvInputHint.getPaddingRight();
            final int hintPadBottom = tvInputHint.getPaddingBottom();
            final int statusPadLeft = statusScroll.getPaddingLeft();
            final int statusPadTop = statusScroll.getPaddingTop();
            final int statusPadRight = statusScroll.getPaddingRight();
            final int statusPadBottom = statusScroll.getPaddingBottom();
            root.setOnApplyWindowInsetsListener((v, insets) -> {
                Insets bars = insets.getInsets(
                        WindowInsets.Type.systemBars() | WindowInsets.Type.displayCutout());
                topBar.setPadding(
                        topPadLeft + bars.left,
                        topPadTop + bars.top,
                        topPadRight + bars.right,
                        topPadBottom);
                tvInputHint.setPadding(
                        hintPadLeft + bars.left,
                        hintPadTop,
                        hintPadRight + bars.right,
                        hintPadBottom);
                statusScroll.setPadding(
                        statusPadLeft + bars.left,
                        statusPadTop,
                        statusPadRight + bars.right,
                        statusPadBottom + bars.bottom);
                listRows.setPadding(
                        listPadLeft + bars.left,
                        listPadTop,
                        listPadRight + bars.right,
                        listPadBottom + bars.bottom);
                return insets;
            });
            root.requestApplyInsets();
        } else {
            root.setFitsSystemWindows(true);
        }
    }

    private void selectSlot(int slot) {
        openMode(slot, activeModeType, activeSubType);
    }

    private void openMode(int slot, int modeType, int subType) {
        if (slot == activeSlot && modeType == activeModeType && subType == activeSubType
                && (sessionOpen || openInFlight)) {
            return;
        }
        ++probeSeq;  // Invalidate any in-flight startup probe callback.
        final int seq = ++sessionSeq;  // Invalidate any in-flight endSession()/openSession() callback.
        openInFlight = true;
        stopAutoRefresh();
        sessionOpen = false;
        syncBackCallback();
        activeSlot = slot;
        activeModeType = modeType;
        activeSubType = subType;
        selectedRowIndex = -1;
        lastDisplayedFrame = null;
        menuStack.clear();
        rowItems.clear();
        currentScreenIsAsciiInput = false;
        currentScreenIsLiveStatus = false;
        adapter.notifyDataSetChanged();
        tvBadge.setText("Switching...");
        if (destroyed || executor.isShutdown()) return;
        executor.execute(() -> {
            if (executorOpenSlot != -1 && activeTransport != null) {
                activeTransport.closeSession(executorOpenSlot);
                executorOpenSlot = -1;
            }
            if (activeTransport != null && lastProbe != null
                    && lastProbe.rawJson.contains("\"liveSupported\":true")) {
                openLiveSessionOnExecutor(activeTransport, slot, modeType, subType, seq);
            } else {
                runOnUiThread(() -> {
                    if (seq == sessionSeq && !destroyed && !isFinishing() && !isDestroyed()) {
                        runProbeAndRefresh();
                    }
                });
            }
        });
    }

    private void runProbeAndRefresh() {
        if (destroyed || isFinishing() || isDestroyed() || executor.isShutdown()) return;
        final int seq = ++probeSeq;
        final int targetSlot = activeSlot;
        tvBadge.setText("Probing...");
        executor.execute(() -> {
            long probeStartMs = SystemClock.elapsedRealtime();
            ServiceModeTransport.ProbeResult mp = moduleTransport.probe();
            // Briefly retry if the previous Activity/client is still releasing the single-client socket
            // (fast errors like daemon_busy_single_client or Broken pipe); stop retrying if a probe
            // stalled past 2s so an unresponsive daemon does not hang "Probing..." for a minute.
            for (int retry = 0; retry < 12
                    && (!mp.reachable
                        || (mp.summary != null && mp.summary.contains("daemon_busy_single_client"))); retry++) {
                if (SystemClock.elapsedRealtime() - probeStartMs >= 2000L
                        && !(mp.summary != null && mp.summary.contains("daemon_busy_single_client"))) {
                    break;
                }
                try {
                    Thread.sleep(300);
                } catch (InterruptedException ie) {
                    Thread.currentThread().interrupt();
                    break;
                }
                if (destroyed || seq != probeSeq) return;
                mp = moduleTransport.probe();
            }
            // Fail-closed policy: only connect via authenticated ModuleSocketTransport.
            ServiceModeTransport selected = mp.reachable ? moduleTransport : null;
            ServiceModeTransport.ProbeResult chosen = mp;
            final ServiceModeTransport fTransport = selected;
            final ServiceModeTransport.ProbeResult fProbe = chosen;
            final ServiceModeTransport.ProbeResult fMp = mp;
            runOnUiThread(() -> {
                if (destroyed || isFinishing() || isDestroyed() || seq != probeSeq) return;  // Drop stale probe callback.
                activeTransport = fTransport;
                lastProbe = fProbe;
                lastModuleProbe = fMp;
                if (fTransport == null) {
                    openInFlight = false;
                    tvBadge.setText("Inactive");
                    tvBadge.setTextColor(getColor(R.color.sm_badge_warn));
                    statusScroll.setVisibility(View.VISIBLE);
                    tvStatusCard.setText(
                            "Module / Root bridge inactive (fail-closed).\n\n"
                            + "Expected socket: " + ModuleSocketTransport.SOCKET_PATH + "\n"
                            + "Last check: " + fProbe.summary + "\n\n"
                            + "Open ⋮ → Help → Diagnostics for details.");
                } else {
                    boolean isJson = fProbe.rawJson != null && fProbe.rawJson.startsWith("{");
                    boolean liveOk = isJson && fProbe.rawJson.contains("\"liveSupported\":true");
                    String daemonVer = isJson ? extractJsonString(fProbe.rawJson, "daemonVersion", "") : "";
                    boolean versionMismatch = !daemonVer.isEmpty() && !APP_VERSION.equals(daemonVer);
                    tvBadge.setText(String.format(Locale.US, "%s · %s · %s",
                            fProbe.chipset, fProbe.hal, fProbe.summary));
                    tvBadge.setTextColor(getColor(liveOk
                            ? R.color.sm_badge_live : R.color.sm_badge_warn));
                    if (liveOk) {
                        if (versionMismatch) {
                            toast("Version mismatch: app v" + APP_VERSION + " vs module v" + daemonVer);
                        }
                        openLiveSession(fTransport, targetSlot);
                    } else if (!isJson || (fProbe.summary != null && fProbe.summary.startsWith("Err:"))) {
                        openInFlight = false;
                        statusScroll.setVisibility(View.VISIBLE);
                        tvStatusCard.setText(
                                "Bridge / Authentication Error\n\n"
                                + (fProbe.rawJson.isEmpty() ? fProbe.summary : fProbe.rawJson)
                                + "\n\nOpen ⋮ → Help → Diagnostics for details.");
                    } else {
                        openInFlight = false;
                        statusScroll.setVisibility(View.VISIBLE);
                        tvStatusCard.setText(
                                (versionMismatch
                                        ? "Version mismatch: app v" + APP_VERSION + " vs module v" + daemonVer + "\n\n"
                                        : "")
                                + "ModuleSocket Connected (Probe only)\n\n"
                                + (fProbe.rawJson.isEmpty() ? fProbe.summary : fProbe.rawJson));
                    }
                }
            });
        });
    }

    private void openLiveSession(ServiceModeTransport transport, int slot) {
        if (destroyed || executor.isShutdown()) return;
        final int seq = ++sessionSeq;
        openInFlight = true;
        final int modeType = activeModeType;
        final int subType = activeSubType;
        executor.execute(() -> openLiveSessionOnExecutor(transport, slot, modeType, subType, seq));
    }

    private void openLiveSessionOnExecutor(ServiceModeTransport transport, int slot,
                                           int modeType, int subType, int seq) {
        if (seq != sessionSeq || slot != activeSlot
                || modeType != activeModeType || subType != activeSubType) {
            return;
        }
        try {
            byte[] screen = transport.openSession(slot, modeType, subType);
            executorOpenSlot = slot;
            if (seq != sessionSeq || slot != activeSlot
                    || modeType != activeModeType || subType != activeSubType) {
                transport.closeSession(slot);
                executorOpenSlot = -1;
                return;
            }
            DisplayDecoder.Result openRes = decodeDisplay(screen);
            for (int attempt = 0; attempt < 4
                    && seq == sessionSeq
                    && slot == activeSlot && modeType == activeModeType && subType == activeSubType
                    && ServiceModeMenuParser.isEchoOrEmpty(openRes, null); attempt++) {
                try {
                    Thread.sleep(ServiceModeMenuParser.REFRESH_DELAY_FAST_MS);
                } catch (InterruptedException ie) {
                    Thread.currentThread().interrupt();
                    break;
                }
                if (seq != sessionSeq || slot != activeSlot
                        || modeType != activeModeType || subType != activeSubType) {
                    break;
                }
                screen = refreshWithRetry(transport, slot, modeType, 2);
                openRes = decodeDisplay(screen);
            }
            if (seq != sessionSeq || slot != activeSlot
                    || modeType != activeModeType || subType != activeSubType) {
                transport.closeSession(slot);
                executorOpenSlot = -1;
                return;
            }
            final byte[] finalScreen = screen;
            final DecodedScreen decoded = buildDecodedScreen(openRes);
            runOnUiThread(() -> {
                if (destroyed || isFinishing() || isDestroyed()
                        || seq != sessionSeq
                        || slot != activeSlot || modeType != activeModeType || subType != activeSubType) return;
                openInFlight = false;
                sessionOpen = true;
                refreshPaused = false;
                lastDisplayedFrame = finalScreen;
                syncBackCallback();
                updateLiveBadge();
                if (isActivityResumed) {
                    mainHandler.removeCallbacks(idleDrainRunnable);
                    mainHandler.postDelayed(idleDrainRunnable, AUTO_REFRESH_INTERVAL_MS);
                } else if (!destroyed) {
                    // Session opened after the user left the app; still schedule background close.
                    mainHandler.removeCallbacks(backgroundCloseRunnable);
                    mainHandler.postDelayed(backgroundCloseRunnable, BACKGROUND_CLOSE_DELAY_MS);
                }
                if (decoded != null) {
                    applyDecodedScreen(decoded, false);
                } else {
                    statusScroll.setVisibility(View.VISIBLE);
                    tvStatusCard.setText("Waiting for modem screen...\n\nTap here to refresh.");
                }
            });
        } catch (IOException e) {
            if (executorOpenSlot == slot) {
                transport.closeSession(slot);
                executorOpenSlot = -1;
            }
            if (seq != sessionSeq || slot != activeSlot
                    || modeType != activeModeType || subType != activeSubType) return;
            runOnUiThread(() -> {
                if (destroyed || isFinishing() || isDestroyed()
                        || seq != sessionSeq
                        || slot != activeSlot || modeType != activeModeType || subType != activeSubType) return;
                openInFlight = false;
                sessionOpen = false;
                syncBackCallback();
                tvBadge.setText("Error");
                tvBadge.setTextColor(getColor(R.color.sm_badge_warn));
                statusScroll.setVisibility(View.VISIBLE);
                boolean exynosSim2 = slot == 1 && lastProbe != null
                        && "exynos".equalsIgnoreCase(lastProbe.chipset);
                if (exynosSim2) {
                    tvStatusCard.setText(
                            "SIM 2 direct open failed on Exynos (" + e.getMessage() + ").\n\n"
                            + "Newer Exynos modems require opening SIM 1 and selecting SIM inside the menu.\n\n"
                            + "Tap here to open SIM 1.");
                } else {
                    tvStatusCard.setText("Failed to open ServiceMode session (SIM " + (slot + 1) + "):\n\n" + e.getMessage());
                }
            });
        }
    }

    private void sendKeyInput(String raw) {
        sendKeyInput(raw, false, false);
    }

    private void sendKeyInput(String raw, boolean appendSubmit) {
        sendKeyInput(raw, appendSubmit, false);
    }

    private void sendKeyInput(String raw, boolean appendSubmit, boolean forceAsciiCodeMode) {
        final ServiceModeTransport t = activeTransport;
        if (t == null || !sessionOpen) {
            toast(t == null ? "Bridge inactive" : "No active session");
            return;
        }
        if (keyInFlight) {
            return;  // Ignore accidental double-taps while a key/echo-poll cycle is in flight.
        }
        final String parsed;
        try {
            boolean isHexPrefixed = forceAsciiCodeMode;
            if (!isHexPrefixed && raw != null) {
                for (String tok : raw.trim().split("[\\s,;]+")) {
                    if (tok.startsWith("0x") || tok.startsWith("0X")) {
                        isHexPrefixed = true;
                        break;
                    }
                }
            }
            parsed = ServiceModeMenuParser.parseKeyInput(raw, isHexPrefixed);
        } catch (IllegalArgumentException e) {
            toast(e.getMessage());
            return;
        }
        final String toSend = appendSubmit ? (parsed + "S") : parsed;
        final int slot = activeSlot;
        final int modeType = activeModeType;
        final byte[] prevFrame = lastDisplayedFrame;
        keyInFlight = true;
        executor.execute(() -> {
            try {
                byte[] last = null;
                for (int i = 0; i < toSend.length(); i++) {
                    if (!sessionOpen) break;
                    if (i > 0) {
                        try {
                            Thread.sleep(80L);
                        } catch (InterruptedException ie) {
                            Thread.currentThread().interrupt();
                            break;
                        }
                    }
                    byte[] frame = SamsungOemFrameEncoder.encodeKey(modeType, toSend.charAt(i));
                    last = t.sendRaw(slot, frame);
                }
                // Samsung CP replies with a key echo/ack first, then populates the next screen.
                // Poll CACHED_SCREEN (200ms initial delay matching ModemServiceMode AnalisysString()).
                byte[] display = last;
                DisplayDecoder.Result res = decodeDisplay(display);
                for (int attempt = 0; attempt < 10 && sessionOpen
                        && (ServiceModeMenuParser.isEchoOrEmpty(res, parsed)
                            || ServiceModeMenuParser.isEchoOrEmpty(res, toSend)
                            || (attempt < 3 && prevFrame != null && display != null
                                && Arrays.equals(prevFrame, display))); attempt++) {
                    try {
                        Thread.sleep(ServiceModeMenuParser.REFRESH_DELAY_FAST_MS);
                    } catch (InterruptedException ie) {
                        Thread.currentThread().interrupt();
                        break;
                    }
                    if (!sessionOpen || slot != activeSlot) break;
                    display = refreshWithRetry(t, slot, modeType, 2);
                    res = decodeDisplay(display);
                }
                if (res != null
                        && !ServiceModeMenuParser.isEchoOrEmpty(res, parsed)
                        && !ServiceModeMenuParser.isEchoOrEmpty(res, toSend)) {
                    final byte[] finalDisplay = display;
                    final DecodedScreen screen = buildDecodedScreen(res);
                    runOnUiThread(() -> {
                        if (sessionOpen && slot == activeSlot && screen != null) {
                            lastDisplayedFrame = finalDisplay;
                            applyDecodedScreen(screen, false);
                        }
                    });
                }
            } catch (IOException e) {
                final String msg = e.getMessage() == null ? "connection lost" : e.getMessage();
                if (executorOpenSlot == slot) {
                    t.closeSession(slot);
                    executorOpenSlot = -1;
                }
                runOnUiThread(() -> {
                    if (!sessionOpen || slot != activeSlot) return;
                    markSessionInterrupted(msg);
                    toast("Send failed: " + msg);
                });
            } catch (IllegalArgumentException e) {
                final String msg = e.getMessage() == null ? "invalid key" : e.getMessage();
                runOnUiThread(() -> toast("Send failed: " + msg));
            } finally {
                keyInFlight = false;
            }
        });
    }

    /**
     * Shared refresh helper used by all four refresh sites. Retries non-fatal RIL rejections
     * (e.g. ERR_REFRESH_REJECTED) up to maxRetries times with a 200ms delay. If retries are
     * exhausted or a fatal error occurs, rethrows so the caller closes the daemon session and
     * shows "Session interrupted".
     */
    private byte[] refreshWithRetry(ServiceModeTransport t, int slot, int modeType, int maxRetries)
            throws IOException {
        IOException lastErr = null;
        for (int attempt = 0; attempt <= maxRetries; attempt++) {
            try {
                return t.sendRaw(slot, SamsungOemFrameEncoder.encodeRefresh(modeType));
            } catch (IOException e) {
                lastErr = e;
                String m = e.getMessage() == null ? "connection lost" : e.getMessage();
                if (attempt < maxRetries && !isFatalSessionError(m) && slot == activeSlot && !destroyed) {
                    try {
                        Thread.sleep(ServiceModeMenuParser.REFRESH_DELAY_FAST_MS);
                    } catch (InterruptedException ie) {
                        Thread.currentThread().interrupt();
                        throw e;
                    }
                    continue;
                }
                throw e;
            }
        }
        throw lastErr;
    }

    private static boolean isFatalSessionError(String msg) {
        if (msg == null || !msg.startsWith("ERR_")) {
            return true;  // Socket EOF, broken pipe, or local I/O drop.
        }
        return msg.contains("ERR_TIMEOUT")
                || msg.contains("ERR_INTERNAL")
                || msg.contains("no_active_session")
                || msg.contains("ERR_NO_ACTIVE_SESSION")
                || msg.contains("ERR_UNVERIFIED_BLOCKED")
                || msg.contains("ERR_RADIO_UNAVAILABLE")
                || msg.contains("ERR_TRANSPORT_FAILED");
    }

    private void markSessionInterrupted(String msg) {
        stopAutoRefresh();
        sessionOpen = false;
        openInFlight = false;
        refreshPaused = false;
        lastDisplayedFrame = null;
        menuStack.clear();
        syncBackCallback();
        selectedRowIndex = -1;
        rowItems.clear();
        currentScreenIsAsciiInput = false;
        currentScreenIsLiveStatus = false;
        adapter.notifyDataSetChanged();
        tvBadge.setText("Closed");
        tvBadge.setTextColor(getColor(R.color.sm_badge_warn));
        tvInputHint.setVisibility(View.GONE);
        statusScroll.setVisibility(View.VISIBLE);
        tvStatusCard.setText("Session interrupted (" + msg + ").\n\nTap here to reconnect.");
    }

    private static String screenFingerprint(List<RowItem> items) {
        if (items == null) return null;
        StringBuilder sb = new StringBuilder();
        int count = 0;
        for (RowItem item : items) {
            if (item == null || item.text == null) continue;
            String t = item.text.trim();
            if (t.isEmpty()) continue;
            if (count > 0) sb.append('\n');
            sb.append(t);
            count++;
            if (count >= 3) break;
        }
        return count > 0 ? sb.toString() : null;
    }

    private boolean isAtRootMenu() {
        return menuStack.size() <= 1;
    }

    private void goBack(boolean fromMenu) {
        if (!sessionOpen) {
            if (fromMenu) {
                toast(activeTransport == null ? "Bridge inactive" : "No active session");
            }
            return;
        }
        if (keyInFlight) return;
        if (isAtRootMenu()) {
            if (fromMenu) {
                toast(activeSubType == SamsungOemFrameEncoder.BASIC_INFO_SUB_TYPE
                        ? "Use Diagnostics to switch to Main Menu"
                        : "Already at the main menu");
            } else {
                moveTaskToBack(true);
            }
        } else if (menuStack.size() == 2) {
            sessionOpen = false;
            selectSlot(activeSlot);  // Reopens cleanly on the opening menu instead of hanging 3.5s.
        } else {
            sendKeyInput("\\");
        }
    }

    private void syncBackCallback() {
        if (Build.VERSION.SDK_INT < 33) return;
        if (sessionOpen && !backCallbackRegistered) {
            if (backCallback == null) {
                backCallback = (OnBackInvokedCallback) () -> {
                    if (sessionOpen && activeTransport != null) {
                        goBack(false);
                    }
                };
            }
            getOnBackInvokedDispatcher().registerOnBackInvokedCallback(
                    OnBackInvokedDispatcher.PRIORITY_DEFAULT, (OnBackInvokedCallback) backCallback);
            backCallbackRegistered = true;
        } else if (!sessionOpen && backCallbackRegistered) {
            unregisterBackCallback();
        }
    }

    private void unregisterBackCallback() {
        if (Build.VERSION.SDK_INT >= 33 && backCallbackRegistered && backCallback != null) {
            getOnBackInvokedDispatcher().unregisterOnBackInvokedCallback(
                    (OnBackInvokedCallback) backCallback);
            backCallbackRegistered = false;
        }
    }

    private void toggleLiveRefreshPause() {
        if (!sessionOpen || !currentScreenIsLiveStatus) return;
        refreshPaused = !refreshPaused;
        setAutoRefreshActive(!refreshPaused);
        updateLiveBadge();
    }

    private void updateLiveBadge() {
        if (!sessionOpen) return;
        if (currentScreenIsLiveStatus && refreshPaused) {
            tvBadge.setText("PAUSED");
            tvBadge.setTextColor(getColor(R.color.sm_badge_warn));
            return;
        }
        String suffix = autoRefreshEnabled ? " ↻" : "";
        tvBadge.setText("LIVE" + suffix);
        tvBadge.setTextColor(getColor(autoRefreshEnabled
                ? R.color.sm_badge_refresh : R.color.sm_badge_live));
    }

    private void setAutoRefreshActive(boolean active) {
        if (active == autoRefreshEnabled) return;
        autoRefreshEnabled = active;
        if (active && sessionOpen && activeTransport != null) {
            getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
            mainHandler.removeCallbacks(autoRefreshRunnable);
            mainHandler.postDelayed(autoRefreshRunnable, AUTO_REFRESH_INTERVAL_MS);
        } else {
            getWindow().clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
            mainHandler.removeCallbacks(autoRefreshRunnable);
        }
        if (sessionOpen) {
            updateLiveBadge();
        }
    }

    private void stopAutoRefresh() {
        setAutoRefreshActive(false);
    }

    private DisplayDecoder.Result decodeDisplay(byte[] payload) {
        if (payload == null || payload.length == 0) return null;
        return decoder.decodeAuto(payload);
    }

    private DecodedScreen buildDecodedScreen(DisplayDecoder.Result res) {
        if (res == null || res.status != DisplayDecoder.Status.DISPLAY) return null;
        int lastNonEmpty = -1;
        for (int i = res.rows.size() - 1; i >= 0; i--) {
            String t = res.rows.get(i).text;
            if (t != null && !t.trim().isEmpty()) {
                lastNonEmpty = i;
                break;
            }
        }
        int count = lastNonEmpty + 1;
        List<RowItem> items = new ArrayList<>(count);
        List<String> texts = new ArrayList<>(count);
        for (int i = 0; i < count; i++) {
            String t = res.rows.get(i).text;
            if (t == null) t = "";
            texts.add(t);
            items.add(new RowItem(t, ServiceModeMenuParser.extractSelectableKey(t)));
        }
        boolean isEnd = ServiceModeMenuParser.isEndServiceModeScreen(texts);
        boolean isAscii = !isEnd && ServiceModeMenuParser.isAsciiInputScreen(texts);
        boolean isLive = !isEnd && !isAscii && ServiceModeMenuParser.isLiveStatusScreen(texts);
        return new DecodedScreen(items, isAscii, isEnd, isLive);
    }

    private void applyDecodedScreen(DecodedScreen screen, boolean isRefresh) {
        if (screen != null && !screen.isEndScreen) {
            String fp = screenFingerprint(screen.items);
            if (fp != null) {
                if (menuStack.isEmpty()) {
                    menuStack.add(fp);
                } else {
                    int existingIdx = menuStack.indexOf(fp);
                    if (existingIdx >= 0) {
                        while (menuStack.size() > existingIdx + 1) {
                            menuStack.remove(menuStack.size() - 1);
                        }
                    } else if (isRefresh) {
                        // Never push new entries on auto-refresh/IND_EVENT ticks; update top in place
                        // only for non-root live screens so stack size stays bounded.
                        if (menuStack.size() > 1) {
                            menuStack.set(menuStack.size() - 1, fp);
                        }
                    } else {
                        menuStack.add(fp);
                    }
                }
            }
        }
        rowItems.clear();
        rowItems.addAll(screen.items);
        currentScreenIsAsciiInput = screen.isAsciiInput;
        currentScreenIsLiveStatus = screen.isLiveStatus;
        selectedRowIndex = -1;
        adapter.notifyDataSetChanged();
        statusScroll.setVisibility(View.GONE);
        tvInputHint.setVisibility(screen.isAsciiInput ? View.VISIBLE : View.GONE);
        if (screen.isEndScreen) {
            endSession(false);
            return;
        }
        if (!screen.isLiveStatus) {
            refreshPaused = false;
        }
        setAutoRefreshActive(screen.isLiveStatus && !refreshPaused);
        updateLiveBadge();
    }

    private void endSession() {
        endSession(true);
    }

    private void endSession(boolean sendCloseToModem) {
        final ServiceModeTransport t = activeTransport;
        if (t == null || (!sessionOpen && !openInFlight)) {
            toast(t == null ? "Bridge inactive" : "No active session");
            return;
        }
        ++probeSeq;  // Cancel any in-flight startup probe callback.
        final int seq = ++sessionSeq;
        stopAutoRefresh();
        mainHandler.removeCallbacks(idleDrainRunnable);
        sessionOpen = false;
        openInFlight = false;
        refreshPaused = false;
        lastDisplayedFrame = null;
        menuStack.clear();
        syncBackCallback();
        final int slot = activeSlot;
        executor.execute(() -> {
            if (sendCloseToModem) {
                t.closeSession(slot);
            } else {
                t.closeSessionLocal(slot);
            }
            executorOpenSlot = -1;
            runOnUiThread(() -> {
                if (seq != sessionSeq || destroyed || isFinishing() || isDestroyed()) return;
                selectedRowIndex = -1;
                rowItems.clear();
                currentScreenIsAsciiInput = false;
                currentScreenIsLiveStatus = false;
                adapter.notifyDataSetChanged();
                tvBadge.setText("Closed");
                tvBadge.setTextColor(getColor(R.color.sm_badge_warn));
                tvInputHint.setVisibility(View.GONE);
                statusScroll.setVisibility(View.VISIBLE);
                tvStatusCard.setText("ServiceMode session closed (SIM " + (slot + 1) + ").\n\nTap here or use ⋮ → Help → Diagnostics to reconnect.");
                if (isActivityResumed) {
                    toast("Session closed (SIM " + (slot + 1) + ")");
                }
            });
        });
    }

    private void showKeyInputDialog() {
        LinearLayout container = new LinearLayout(this);
        container.setOrientation(LinearLayout.VERTICAL);
        container.setPadding(48, 16, 48, 8);

        EditText input = new EditText(this);
        input.setSingleLine(true);
        input.setImeOptions(EditorInfo.IME_ACTION_DONE);
        container.addView(input);

        CheckBox cbSubmit = new CheckBox(this);
        cbSubmit.setText("Submit with 'S'");
        cbSubmit.setChecked(currentScreenIsAsciiInput);
        container.addView(cbSubmit);

        CheckBox cbCodes = new CheckBox(this);
        cbCodes.setText("ASCII/Hex codes");
        cbCodes.setChecked(false);
        container.addView(cbCodes);

        TextView tvPreview = new TextView(this);
        tvPreview.setTypeface(Typeface.MONOSPACE);
        tvPreview.setTextSize(12f);
        tvPreview.setPadding(8, 8, 8, 0);
        tvPreview.setVisibility(View.GONE);
        container.addView(tvPreview);

        Runnable updatePreview = () -> {
            String raw = input.getText().toString();
            boolean codeMode = cbCodes.isChecked();
            if (!codeMode && raw != null) {
                for (String tok : raw.trim().split("[\\s,;]+")) {
                    if (tok.startsWith("0x") || tok.startsWith("0X")) {
                        codeMode = true;
                        break;
                    }
                }
            }
            if (!codeMode || raw == null || raw.trim().isEmpty()) {
                tvPreview.setVisibility(View.GONE);
                return;
            }
            tvPreview.setVisibility(View.VISIBLE);
            try {
                String parsed = ServiceModeMenuParser.parseKeyInput(raw, true);
                StringBuilder sb = new StringBuilder("Will send: ");
                for (int i = 0; i < parsed.length(); i++) {
                    if (i > 0) sb.append(' ');
                    sb.append(parsed.charAt(i));
                }
                if (cbSubmit.isChecked()) sb.append(" S");
                tvPreview.setText(sb.toString());
                tvPreview.setTextColor(getColor(R.color.sm_badge_live));
            } catch (IllegalArgumentException e) {
                tvPreview.setText(e.getMessage());
                tvPreview.setTextColor(getColor(R.color.sm_badge_warn));
            }
        };
        input.addTextChangedListener(new TextWatcher() {
            @Override public void beforeTextChanged(CharSequence s, int start, int count, int after) {}
            @Override public void onTextChanged(CharSequence s, int start, int before, int count) {}
            @Override public void afterTextChanged(Editable s) { updatePreview.run(); }
        });
        cbCodes.setOnCheckedChangeListener((btn, checked) -> updatePreview.run());
        cbSubmit.setOnCheckedChangeListener((btn, checked) -> updatePreview.run());

        AlertDialog dialog = new AlertDialog.Builder(this)
                .setTitle("Key input")
                .setMessage("Please enter value")
                .setView(container)
                .setPositiveButton("OK", (d, w) -> {
                    sendKeyInput(input.getText().toString(), cbSubmit.isChecked(), cbCodes.isChecked());
                })
                .setNegativeButton("CANCEL", null)
                .create();
        input.setOnEditorActionListener((v, actionId, event) -> {
            if (actionId == EditorInfo.IME_ACTION_DONE
                    || (event != null && event.getKeyCode() == KeyEvent.KEYCODE_ENTER
                        && event.getAction() == KeyEvent.ACTION_DOWN)) {
                dialog.getButton(AlertDialog.BUTTON_POSITIVE).performClick();
                return true;
            }
            return false;
        });
        Window win = dialog.getWindow();
        if (win != null) {
            win.setSoftInputMode(WindowManager.LayoutParams.SOFT_INPUT_STATE_VISIBLE);
        }
        dialog.show();
        input.requestFocus();
    }

    private void showHelpDialog() {
        String msg = "ServiceMode Navigation:\n\n"
                + "• Tap any selectable menu item (e.g. [1], [A], 1.) to select it.\n"
                + "• Non-menu live screens auto-refresh every 1.5s.\n"
                + "• Long-press the LIVE badge for Diagnostics (and optional SIM switching).\n"
                + "• Long-press any row to copy its text.\n"
                + "• System Back or ⋮ → Back returns to the previous menu.\n"
                + "• ⋮ → Key Input accepts keys/strings or 0x.. hex ASCII codes (for AP/NET1/NET2).\n"
                + "• ⋮ → Select opens Select Row (or activates the selected item).\n"
                + "• ⋮ → END closes the active modem session.";
        new AlertDialog.Builder(this)
                .setTitle("Help")
                .setMessage(msg)
                .setPositiveButton("Diagnostics", (d, w) -> showDiagnosticsDialog())
                .setNegativeButton("Close", null)
                .show();
    }

    private void showDiagnosticsDialog() {
        String text;
        if (lastProbe == null) {
            text = "ServiceMode v" + APP_VERSION + "\n\nNo probe data yet.";
        } else {
            String daemonVer = extractJsonString(lastProbe.rawJson, "daemonVersion", "unknown");
            String mismatch = (!"unknown".equals(daemonVer) && !APP_VERSION.equals(daemonVer))
                    ? "  [MISMATCH]" : "";
            text = "ServiceMode v" + APP_VERSION
                    + "\nModule Version: v" + daemonVer + mismatch
                    + "\nActive Backend: " + lastProbe.backend
                    + "\nChipset: " + lastProbe.chipset
                    + "\nHAL: " + lastProbe.hal
                    + "\nStatus: " + lastProbe.summary
                    + "\n\n[ModuleSocket]\nReachable: " + (lastModuleProbe != null && lastModuleProbe.reachable)
                    + "\nDetail: " + (lastModuleProbe != null ? lastModuleProbe.summary : "n/a")
                    + "\n\n[Active Payload]\n" + lastProbe.rawJson;
        }
        final int otherSlot = activeSlot == 0 ? 1 : 0;
        final boolean liveSupported = lastProbe != null
                && lastProbe.rawJson.contains("\"liveSupported\":true");
        final boolean inBasicInfo = activeSubType == SamsungOemFrameEncoder.BASIC_INFO_SUB_TYPE;

        ScrollView scroll = new ScrollView(this);
        LinearLayout content = new LinearLayout(this);
        content.setOrientation(LinearLayout.VERTICAL);
        content.setPadding(48, 24, 48, 12);

        TextView tvDiag = new TextView(this);
        tvDiag.setText(text);
        tvDiag.setTypeface(Typeface.MONOSPACE);
        tvDiag.setTextSize(12f);
        tvDiag.setTextIsSelectable(true);
        content.addView(tvDiag);

        AlertDialog.Builder b = new AlertDialog.Builder(this)
                .setTitle("Diagnostics")
                .setView(scroll)
                .setPositiveButton("Copy", (d, w) -> copyText("ServiceMode Diag", text))
                .setNegativeButton("Close", null);
        if (liveSupported) {
            if (!sessionOpen) {
                b.setNeutralButton("Reconnect", (d, w) -> selectSlot(activeSlot));
            } else {
                b.setNeutralButton("Switch to SIM " + (otherSlot + 1), (d, w) -> selectSlot(otherSlot));
            }
        } else {
            b.setNeutralButton("Refresh", (d, w) -> runProbeAndRefresh());
        }
        scroll.addView(content);
        AlertDialog dialog = b.create();
        if (liveSupported) {
            Button btnMode = new Button(this);
            btnMode.setText(inBasicInfo ? "Open Main Menu" : "Open *#0011# Basic Info");
            LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
            lp.topMargin = 24;
            btnMode.setLayoutParams(lp);
            btnMode.setOnClickListener(v -> {
                dialog.dismiss();
                if (inBasicInfo) {
                    openMode(activeSlot,
                            SamsungOemFrameEncoder.VERIFIED_SERVICE_MODE_TYPE,
                            SamsungOemFrameEncoder.VERIFIED_SERVICE_MODE_SUB_TYPE);
                } else {
                    openMode(activeSlot,
                            SamsungOemFrameEncoder.BASIC_INFO_MODE_TYPE,
                            SamsungOemFrameEncoder.BASIC_INFO_SUB_TYPE);
                }
            });
            content.addView(btnMode);
        }
        dialog.show();
    }

    private void copyText(String label, String text) {
        ClipboardManager cm = (ClipboardManager) getSystemService(Context.CLIPBOARD_SERVICE);
        if (cm != null) {
            cm.setPrimaryClip(ClipData.newPlainText(label, text));
            toast("Copied");
        }
    }

    private static String extractJsonString(String json, String key, String fallback) {
        if (json == null) return fallback;
        String needle = "\"" + key + "\":\"";
        int idx = json.indexOf(needle);
        if (idx < 0) return fallback;
        int start = idx + needle.length();
        int end = json.indexOf('"', start);
        return end > start ? json.substring(start, end) : fallback;
    }

    private void toast(String msg) {
        Toast.makeText(this, msg, Toast.LENGTH_SHORT).show();
    }
}
