package textphone;

import android.app.*;
import android.content.*;
import android.graphics.Color;
import android.graphics.drawable.GradientDrawable;
import android.os.*;
import android.view.*;
import android.widget.*;
import java.nio.charset.StandardCharsets;
import java.util.*;

public final class Phone {
    private static final Handler UI = new Handler(Looper.getMainLooper());
    private static final TreeMap<String, List<String>> CHATS = new TreeMap<>(String.CASE_INSENSITIVE_ORDER);
    private static final Set<String> UNREAD = new TreeSet<>(String.CASE_INSENSITIVE_ORDER);
    private static Activity activity;
    private static Button bubble;
    private static Dialog dialog;
    private static LinearLayout body;
    private static String open;

    private static native boolean send(byte[] command);

    public static void start() {
        UI.post(new Runnable() {
            public void run() {
                attach();
                UI.postDelayed(this, 1000);
            }
        });
    }

    public static void receive(byte[] from, byte[] message) {
        final String name = new String(from, StandardCharsets.UTF_8);
        final String text = new String(message, StandardCharsets.UTF_8);
        UI.post(() -> {
            chat(name).add(name + ": " + text);
            if (dialog == null || !name.equalsIgnoreCase(open)) {
                UNREAD.add(name);
                if (activity != null) Toast.makeText(activity, "New message from " + name, Toast.LENGTH_SHORT).show();
            } else {
                showChat(name);
            }
            badge();
        });
    }

    private static List<String> chat(String name) {
        return CHATS.computeIfAbsent(name, k -> new ArrayList<>());
    }

    private static Activity current() {
        try {
            Class<?> at = Class.forName("android.app.ActivityThread");
            Object thread = at.getMethod("currentActivityThread").invoke(null);
            java.lang.reflect.Field all = at.getDeclaredField("mActivities");
            all.setAccessible(true);
            for (Object record : ((Map<?, ?>) all.get(thread)).values()) {
                java.lang.reflect.Field paused = record.getClass().getDeclaredField("paused");
                paused.setAccessible(true);
                if (paused.getBoolean(record)) continue;
                java.lang.reflect.Field a = record.getClass().getDeclaredField("activity");
                a.setAccessible(true);
                return (Activity) a.get(record);
            }
        } catch (Exception e) {
            android.util.Log.e("TextPhone", "no activity", e);
        }
        return null;
    }

    private static void attach() {
        Activity now = current();
        if (now == null || now == activity) return;
        activity = now;
        dialog = null;
        bubble = button("\uD83D\uDCF1", v -> show());
        FrameLayout.LayoutParams p = new FrameLayout.LayoutParams(dp(52), dp(52), Gravity.START | Gravity.CENTER_VERTICAL);
        p.leftMargin = dp(8);
        activity.addContentView(bubble, p);
        badge();
    }

    private static void badge() {
        if (bubble != null) bubble.setText(UNREAD.isEmpty() ? "\uD83D\uDCF1" : "\uD83D\uDCE9");
    }

    private static int dp(int v) {
        return (int) (v * activity.getResources().getDisplayMetrics().density);
    }

    private static GradientDrawable box(int color) {
        GradientDrawable d = new GradientDrawable();
        d.setColor(color);
        d.setCornerRadius(dp(14));
        return d;
    }

    private static Button button(String label, View.OnClickListener click) {
        Button b = new Button(activity);
        b.setText(label);
        b.setAllCaps(false);
        b.setTextColor(Color.WHITE);
        b.setBackground(box(0xFF2F6FED));
        b.setOnClickListener(click);
        return b;
    }

    private static TextView label(String text) {
        TextView t = new TextView(activity);
        t.setText(text);
        t.setTextColor(Color.WHITE);
        t.setTextSize(15);
        t.setPadding(0, dp(4), 0, dp(4));
        return t;
    }

    private static EditText field(String hint) {
        EditText e = new EditText(activity);
        e.setHint(hint);
        e.setSingleLine(true);
        e.setTextColor(Color.WHITE);
        e.setHintTextColor(Color.GRAY);
        // Keep the keyboard from taking over the whole landscape screen.
        e.setImeOptions(android.view.inputmethod.EditorInfo.IME_FLAG_NO_EXTRACT_UI);
        return e;
    }

    private static void show() {
        body = new LinearLayout(activity);
        body.setOrientation(LinearLayout.VERTICAL);
        body.setPadding(dp(14), dp(10), dp(14), dp(10));
        body.setBackground(box(0xF0161B26));
        dialog = new Dialog(activity);
        dialog.requestWindowFeature(Window.FEATURE_NO_TITLE);
        dialog.setContentView(body);
        dialog.getWindow().setBackgroundDrawableResource(android.R.color.transparent);
        dialog.setOnDismissListener(d -> { dialog = null; open = null; });
        showList();
        dialog.show();
        dialog.getWindow().setLayout(dp(360), ViewGroup.LayoutParams.MATCH_PARENT);
    }

    private static LinearLayout scrolling() {
        ScrollView scroll = new ScrollView(activity);
        LinearLayout list = new LinearLayout(activity);
        list.setOrientation(LinearLayout.VERTICAL);
        scroll.addView(list);
        body.addView(scroll, new LinearLayout.LayoutParams(-1, 0, 1));
        scroll.post(() -> scroll.fullScroll(View.FOCUS_DOWN));
        return list;
    }

    private static void showList() {
        open = null;
        body.removeAllViews();
        body.addView(label("TextPhone"));
        EditText name = field("Player name");
        body.addView(name);
        body.addView(button("New chat", v -> {
            String n = name.getText().toString().trim();
            if (!n.isEmpty()) showChat(n);
        }));
        LinearLayout list = scrolling();
        for (String n : CHATS.keySet())
            list.addView(button(n + (UNREAD.contains(n) ? "  \u2022 new" : ""), v -> showChat(n)));
    }

    private static void showChat(String name) {
        EditText old = body.findViewWithTag(name);
        String draft = old == null ? "" : old.getText().toString();
        open = name;
        UNREAD.remove(name);
        badge();
        body.removeAllViews();
        body.addView(button("\u2190 " + name, v -> showList()));
        LinearLayout list = scrolling();
        for (String line : chat(name)) list.addView(label(line));
        EditText input = field("Message");
        input.setTag(name);
        input.setText(draft);
        body.addView(input);
        body.addView(button("Send", v -> {
            String text = input.getText().toString().trim();
            if (text.isEmpty()) return;
            String command = "/msg \"" + name + "\" #phone " + text;
            if (send(command.getBytes(StandardCharsets.UTF_8))) {
                chat(name).add("You: " + text);
                showChat(name);
                ((EditText) body.findViewWithTag(name)).setText("");
                return;
            }
            // Not ready until one /msg has been typed this session.
            ((ClipboardManager) activity.getSystemService(Context.CLIPBOARD_SERVICE))
                    .setPrimaryClip(ClipData.newPlainText("TextPhone", command));
            dialog.dismiss();
            Toast.makeText(activity, "Copied. Paste this one into chat to enable Send.", Toast.LENGTH_LONG).show();
        }));
    }
}
