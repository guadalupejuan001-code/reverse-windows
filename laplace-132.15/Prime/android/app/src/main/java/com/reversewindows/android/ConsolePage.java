package com.reversewindows.android;

import android.graphics.Typeface;
import android.os.Build;
import android.view.Gravity;
import android.view.View;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;

import java.util.ArrayList;
import java.util.Locale;

/** Two-pane layout used by the configuration and measurement windows. */
final class ConsolePage extends LinearLayout {
    private final MainActivity a;
    private final LinearLayout tabs, stack;
    private final ScrollView content;
    private final TextView title;
    private final ArrayList<Button> choices=new ArrayList<>();
    private final ArrayList<LinearLayout> sections=new ArrayList<>();
    private Runnable onChange=()->{};
    ConsolePage(MainActivity a,ScrollView scroll,String name,Runnable back,String other,Runnable switchPage) {
        super(a);this.a=a;this.content=scroll;setOrientation(HORIZONTAL);
        if (Build.VERSION.SDK_INT >= 28) setAccessibilityPaneTitle(name);
        ScrollView railScroll=new ScrollView(a);railScroll.setFillViewport(true);
        int width=Math.max(98,Math.min(146,a.getResources().getConfiguration().screenWidthDp/6));
        addView(railScroll,new LayoutParams(a.dp(width),-1));
        LinearLayout rail=new LinearLayout(a);rail.setOrientation(VERTICAL);rail.setPadding(a.dp(6),a.dp(4),a.dp(6),a.dp(4));railScroll.addView(rail);
        Button home=a.action("‹  Consola",false,back);home.setBackground(a.panel(MainActivity.PANEL,5,MainActivity.BORDER));
        rail.addView(home,new LayoutParams(-1,a.dp(40)));
        TextView nameView=a.label(name.toUpperCase(Locale.ROOT),10,0xffa8bac4);nameView.setTypeface(Typeface.DEFAULT_BOLD);
        a.panelLabel(nameView);rail.addView(nameView,new LayoutParams(-1,-2));
        tabs=new LinearLayout(a);tabs.setOrientation(VERTICAL);rail.addView(tabs);
        rail.addView(new View(a),new LayoutParams(1,0,1));
        Button jump=a.action(other,false,switchPage);jump.setBackground(a.panel(MainActivity.PANEL,5,MainActivity.BORDER));
        jump.setTextColor(0xffa5ead7);rail.addView(jump,new LayoutParams(-1,a.dp(40)));
        addView(scroll,new LayoutParams(0,-1,1));scroll.setFillViewport(true);
        stack=new LinearLayout(a);stack.setOrientation(VERTICAL);stack.setPadding(a.dp(12),a.dp(8),a.dp(12),a.dp(12));scroll.addView(stack);
        title=a.label("",23,MainActivity.TEXT);title.setTypeface(Typeface.DEFAULT_BOLD);
        a.panelLabel(title);
        stack.addView(title, new LayoutParams(-2, -2));
    }
    LinearLayout tab(String label,String heading){
        final int index=sections.size();
        Button button=a.action(label,false,()->select(index));
        button.setContentDescription(label);button.setGravity(Gravity.CENTER_VERTICAL|Gravity.START);button.setMinHeight(0);
        button.setPadding(a.dp(7),0,a.dp(2),0);tabs.addView(button,new LayoutParams(-1,a.dp(39)));
        choices.add(button);
        LinearLayout panel=new LinearLayout(a);panel.setOrientation(VERTICAL);panel.setTag(heading);sections.add(panel);
        stack.addView(panel,new LayoutParams(-1,-2));
        if(index==0)select(0);else {panel.setVisibility(GONE);button.setBackground(a.panel(MainActivity.PANEL,5,MainActivity.BORDER));}
        return panel;
    }
    void changed(Runnable action){onChange=action;}
    void select(int selected){
        for(int i=0;i<sections.size();i++){
            boolean active=i==selected;Button btn=choices.get(i);
            sections.get(i).setVisibility(active?VISIBLE:GONE);btn.setSelected(active);
            if(active){btn.setTextColor(0xff8bf1ce);btn.setBackground(a.panel(0xc8213b37,5,0xb0345a52));
                title.setText((String)sections.get(i).getTag());}
            else {btn.setTextColor(0xffc1ced7);btn.setBackground(a.panel(MainActivity.PANEL,5,MainActivity.BORDER));}
        }
        content.scrollTo(0,0);onChange.run();
    }
}
