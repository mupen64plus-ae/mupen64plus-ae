/*
 * Mupen64PlusAE, an N64 emulator for the Android platform
 * 
 * Copyright (C) 2013 Paul Lamb
 * 
 * This file is part of Mupen64PlusAE.
 * 
 * Mupen64PlusAE is free software: you can redistribute it and/or modify it under the terms of the
 * GNU General Public License as published by the Free Software Foundation, either version 3 of the
 * License, or (at your option) any later version.
 * 
 * Mupen64PlusAE is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 * without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
 * GNU General Public License for more details.
 * 
 * You should have received a copy of the GNU General Public License along with Mupen64PlusAE. If
 * not, see <http://www.gnu.org/licenses/>.
 * 
 * Authors: BonzaiThePenguin
 */
package paulscode.android.mupen64plusae;

import android.app.Activity;
import android.content.Context;

import androidx.appcompat.view.menu.MenuBuilder;
import androidx.core.widget.TextViewCompat;

import android.util.AttributeSet;
import android.util.DisplayMetrics;
import android.util.Log;
import android.view.LayoutInflater;
import android.view.Menu;
import android.view.MenuItem;
import android.view.SubMenu;
import android.view.View;
import android.view.ViewGroup;
import android.widget.BaseExpandableListAdapter;
import android.widget.ExpandableListView;
import android.widget.ImageView;
import android.widget.ListView;
import android.widget.TextView;

/* ExpandableListView which stores its data set as a Menu hierarchy */

@SuppressWarnings({"unused", "RedundantSuppression"})
public class MenuListView extends ExpandableListView
{
    private MenuListAdapter mAdapter;
    private OnClickListener mListener;
    private Menu mListData;
    
    public MenuListView( Context context, AttributeSet attrs )
    {
        super( context, attrs );
        mAdapter = null;
        mListener = null;
        mListData = null;
    }
    
    public void setMenuResource( int menuResource )
    {
        Context context = getContext();
        Menu menu = new MenuBuilder( context );
        Activity activity = (Activity) context;
        activity.getMenuInflater().inflate( menuResource, menu );
        setMenu( menu );
    }
    
    public void setMenu( Menu menu )
    {
        mListData = menu;
        mAdapter = new MenuListAdapter( this, menu );
        setAdapter( mAdapter );
        setChoiceMode( ListView.CHOICE_MODE_SINGLE );
        
        // MenuListView uses its own group indicators
        setGroupIndicator( null );

        // Update the expand/collapse group indicators as needed
        setOnGroupExpandListener(groupPosition -> reload());
        setOnGroupCollapseListener(groupPosition -> reload());
        setOnGroupClickListener((parent, view, groupPosition, itemId) -> {

            MenuItem menuItem = mListData.getItem( groupPosition );
            SubMenu submenu = menuItem.getSubMenu();
            if( submenu == null )
            {
                if( mListener != null )
                    mListener.onClick( menuItem );
            }
            return false;
        });
        
        setOnChildClickListener((parent, view, groupPosition, childPosition, itemId) -> {

            MenuItem menuItem = mListData.getItem( groupPosition ).getSubMenu()
                    .getItem( childPosition );
            if( mListener != null )
                mListener.onClick( menuItem );
            return false;
        });
    }
    
    public Menu getMenu()
    {
        return mListData;
    }
    
    public MenuListAdapter getMenuListAdapter()
    {
        return mAdapter;
    }
    
    public void reload()
    {
        if (mAdapter != null) {
            mAdapter.notifyDataSetChanged();
        }
    }
    
    public void setOnClickListener( OnClickListener listener )
    {
        mListener = listener;
    }
    
    public OnClickListener getOnClickListener()
    {
        return mListener;
    }
    
    public View getViewFromMenuId(int menuId)
    {
        final int count = getChildCount();
        for (int i = 0; i < count; i++) {
            final View child = getChildAt(i);
            final Object tag = child.getTag();
            if (tag instanceof MenuListAdapter.ViewHolder && ((MenuListAdapter.ViewHolder) tag).menuItemId == menuId) {
                return child;
            }
        }
        return null;
    }
    
    public static class MenuListAdapter extends BaseExpandableListAdapter
    {
        static final class ViewHolder {
            final TextView text1;
            final TextView text2;
            final ImageView icon;
            final ImageView indicator;
            int menuItemId;

            ViewHolder(View view) {
                text1 = view.findViewById(R.id.text1);
                text2 = view.findViewById(R.id.text2);
                icon = view.findViewById(R.id.icon);
                indicator = view.findViewById(R.id.indicator);
            }
        }

        private final MenuListView mListView;
        private final Menu mListData;
        
        MenuListAdapter( MenuListView listView, Menu listData )
        {
            mListView = listView;
            mListData = listData;
        }
        
        @Override
        public boolean isChildSelectable( int groupPosition, int childPosition )
        {
            return getChild( groupPosition, childPosition ).isEnabled();
        }
        
        @Override
        public MenuItem getChild( int groupPosition, int childPosition )
        {
            return getGroup( groupPosition ).getSubMenu().getItem( childPosition );
        }
        
        @Override
        public long getChildId( int groupPosition, int childPosition )
        {
            return getChild( groupPosition, childPosition ).getItemId();
        }
        
        @Override
        public int getChildrenCount( int groupPosition )
        {
            SubMenu submenu = mListData.getItem( groupPosition ).getSubMenu();
            return ( submenu != null ) ? submenu.size() : 0;
        }
        
        @Override
        public View getChildView( int groupPosition, final int childPosition, boolean isLastChild,
                View convertView, ViewGroup parent )
        {
            View view = convertView;
            ViewHolder holder;
            if (view == null || !(view.getTag() instanceof ViewHolder)) {
                LayoutInflater inflater = LayoutInflater.from(mListView.getContext());
                view = inflater.inflate( R.layout.list_item_menu, parent, false );
                holder = new ViewHolder(view);
                TextViewCompat.setTextAppearance(holder.text1, R.style.Theme_Mupen64plusaeTheme);
                // Indent child views by 30dp
                DisplayMetrics metrics = mListView.getContext().getResources().getDisplayMetrics();
                view.setPadding((int) ( 30 * metrics.density ), view.getPaddingTop(),
                        view.getPaddingRight(), view.getPaddingBottom() );
                view.setTag(holder);
            } else {
                holder = (ViewHolder) view.getTag();
            }
            
            MenuItem item = getChild( groupPosition, childPosition );
            if (item != null)
            {
                holder.menuItemId = item.getItemId();
                holder.text1.setText( item.getTitle() );

                if (item.getTitleCondensed().equals(item.getTitle()))
                {
                    holder.text2.setVisibility( View.GONE );
                }
                else
                {
                    holder.text2.setVisibility( View.VISIBLE );
                    holder.text2.setText( item.getTitleCondensed() );
                }

                try {
                    holder.icon.setImageDrawable( item.getIcon() );
                } catch (android.content.res.Resources.NotFoundException e) {
                    holder.icon.setImageDrawable( null );
                    Log.i("MenuListView", "Item does not have an icon");
                }
                
                if( !item.isCheckable() )
                    holder.indicator.setImageResource( 0x0 );
                else if( item.isChecked() )
                    holder.indicator.setImageResource( R.drawable.ic_check );
                else
                    holder.indicator.setImageResource( R.drawable.ic_box );
            }

            return view;
        }
        
        @Override
        public MenuItem getGroup( int groupPosition )
        {
            return mListData.getItem( groupPosition );
        }
        
        @Override
        public long getGroupId( int groupPosition )
        {
            return getGroup( groupPosition ).getItemId();
        }
        
        @Override
        public int getGroupCount()
        {
            return mListData.size();
        }
        
        @Override
        public View getGroupView( int groupPosition, boolean isExpanded, View convertView,
                ViewGroup parent )
        {
            View view = convertView;
            ViewHolder holder;
            if (view == null || !(view.getTag() instanceof ViewHolder)) {
                LayoutInflater inflater = LayoutInflater.from(mListView.getContext());
                view = inflater.inflate( R.layout.list_item_menu, parent, false );
                holder = new ViewHolder(view);
                TextViewCompat.setTextAppearance(holder.text1, R.style.Theme_Mupen64plusaeTheme);
                view.setTag(holder);
            } else {
                holder = (ViewHolder) view.getTag();
            }
            
            MenuItem item = getGroup( groupPosition );
            if (item != null)
            {
                holder.menuItemId = item.getItemId();
                holder.text1.setText( item.getTitle() );

                if (item.getTitleCondensed().equals(item.getTitle()))
                {
                    holder.text2.setVisibility( View.GONE );
                }
                else
                {
                    holder.text2.setVisibility( View.VISIBLE );
                    holder.text2.setText( item.getTitleCondensed() );
                }

                try {
                    holder.icon.setImageDrawable( item.getIcon() );
                } catch (android.content.res.Resources.NotFoundException e) {
                    holder.icon.setImageDrawable( null );
                    Log.i("MenuListView", "Item does not have an icon");
                }

                if( item.getSubMenu() == null )
                    holder.indicator.setImageResource( 0x0 );
                else if( isExpanded ) {
                    holder.indicator.setImageResource( R.drawable.ic_arrow_u );
                }
                else {
                    holder.indicator.setImageResource(R.drawable.ic_arrow_d);
                }
            }
            
            return view;
        }
        
        @Override
        public boolean hasStableIds()
        {
            return true;
        }
    }

    public interface OnClickListener
    {        
        void onClick( MenuItem menuItem );
    }
}
