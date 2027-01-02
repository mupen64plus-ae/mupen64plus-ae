package paulscode.android.mupen64plusae.netplay.room;

import android.app.Activity;
import android.app.Dialog;
import android.content.Context;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.text.TextUtils;
import android.util.Log;
import android.view.LayoutInflater;
import android.view.View;
import android.view.ViewGroup;
import android.widget.AdapterView;
import android.widget.ArrayAdapter;
import android.widget.Button;
import android.widget.EditText;
import android.widget.LinearLayout;
import android.widget.ListView;
import android.widget.TextView;

import androidx.annotation.NonNull;
import androidx.annotation.Nullable;
import androidx.appcompat.app.AlertDialog;
import androidx.appcompat.app.AlertDialog.Builder;
import androidx.fragment.app.DialogFragment;
import androidx.lifecycle.ViewModel;
import androidx.lifecycle.ViewModelProvider;

import paulscode.android.mupen64plusae.R;

import java.net.InetAddress;
import java.net.UnknownHostException;
import java.util.ArrayList;
import java.util.List;
import java.util.concurrent.atomic.AtomicBoolean;

import paulscode.android.mupen64plusae.util.DeviceUtil;
import paulscode.android.mupen64plusae.util.DisplayWrapper;
import paulscode.android.mupen64plusae.util.Notifier;

public class NetplayClientSetupDialog extends DialogFragment implements AdapterView.OnItemClickListener
{
    static final String TAG = "NpClientSetupDialog";

    public interface OnServerDialogActionListener {
        /**
         * Called when asked to connet
         * @param regId Registration id
         * @param player Player number, 1-4
         * @param videoPlugin Video plugin
         * @param rspPlugin RSP plugin
         * @param address Server address
         * @param port Server port
         */
        void connect(int regId, int player, String videoPlugin, String rspPlugin, InetAddress address, int port);

        /**
         * Called when memulation is started
         */
        void start();

        /**
         * Called when netplay is cancelled
         */
        void cancel();

        /**
         * Attach (or detach with null) the client's relay + UDP hole-punching bridge so it
         * remains active after the setup dialog is dismissed when gameplay begins.
         */
        void attachRelayClientBridge(RelayClientBridge bridge);
    }

    public static class ClientDialogViewModel extends ViewModel {
        final ArrayList<NetplayServer> mServers = new ArrayList<>();
        OnlineNetplayHandler mOnlineNetplayHandler = null;
        volatile RelayClientBridge mRelayClientBridge = null;
        NetplayRoomClient mRoomClient = null;
        boolean mWaiting = false;
        boolean mManualEntry = false;
        boolean mCodeEntry = false;
        boolean mGameStarted = false;
        int mRegisteredServerId = -1;
        final Handler mMainHandler = new Handler(Looper.getMainLooper());
        volatile NetplayClientSetupDialog mCurrentDialog = null;

        void cleanupResources() {
            mMainHandler.removeCallbacksAndMessages(null);
            if (mRoomClient != null) {
                if (mGameStarted) {
                    mRoomClient.stopListening();
                } else {
                    mRoomClient.leaveServer();
                }
                mRoomClient = null;
            }
            if (mOnlineNetplayHandler != null) {
                mOnlineNetplayHandler.disconnect();
                mOnlineNetplayHandler = null;
            }
            if (!mGameStarted && mRelayClientBridge != null) {
                mRelayClientBridge.stop();
                mRelayClientBridge = null;
            }
        }

        @Override
        protected void onCleared() {
            super.onCleared();
            cleanupResources();
            if (mRelayClientBridge != null) {
                mRelayClientBridge.stop();
                mRelayClientBridge = null;
            }
        }
    }

    private static final String ROM_MD5 = "ROM_MD5";

    private ClientDialogViewModel mViewModel = null;
    private ServerListAdapter mServerListAdapter = null;

    private LinearLayout mLinearLayoutWaiting;
    private LinearLayout mLinearLayoutManualEntry;
    private LinearLayout mLinearLayoutCodeEntry;
    private ListView mServerListView;
    private Button mEnterIpButton;
    private Button mEnterCodeButton;

    private String mRomMd5 = "";

    // Activity holding this fragment
    private Activity mActivity;

    public static NetplayClientSetupDialog newInstance(String romMd5)
    {
        NetplayClientSetupDialog frag = new NetplayClientSetupDialog();
        Bundle args = new Bundle();
        args.putString(ROM_MD5, romMd5);
        frag.setArguments(args);
        return frag;
    }

    @Override
    public void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);

        setStyle(DialogFragment.STYLE_NORMAL, R.style.Theme_Mupen64plusaeTheme);
    }

    @Override
    @NonNull
    public Dialog onCreateDialog(Bundle savedInstanceState)
    {
        Bundle args = getArguments();

        if (args == null) {
            args = new Bundle();
        }

        try {
            mActivity = requireActivity();
        } catch (IllegalStateException e) {
            mActivity = null;
            return super.onCreateDialog(savedInstanceState);
        }

        mViewModel = new ViewModelProvider(requireActivity()).get(ClientDialogViewModel.class);
        mViewModel.mCurrentDialog = this;

        mRomMd5 = args.getString(ROM_MD5);

        View dialogView = View.inflate(mActivity, R.layout.netplay_client_setup_dialog, null);

        mServerListView = dialogView.findViewById(R.id.serverList);
        mLinearLayoutWaiting = dialogView.findViewById(R.id.linearLayoutWaiting);
        mLinearLayoutManualEntry = dialogView.findViewById(R.id.linearLayoutManualEntry);
        mLinearLayoutCodeEntry = dialogView.findViewById(R.id.linearLayoutCodeEntry);

        Button cancelButton = dialogView.findViewById(R.id.buttonCancel);
        mEnterIpButton = dialogView.findViewById(R.id.buttonEnterIp);
        mEnterCodeButton = dialogView.findViewById(R.id.buttonEnterCode);

        EditText manualIp = dialogView.findViewById(R.id.ipAddressEditText);
        EditText manualPort = dialogView.findViewById(R.id.portEditText);
        EditText manualCode = dialogView.findViewById(R.id.codeEditText);

        applyUiState();

        mServerListAdapter = new ServerListAdapter(mActivity, mViewModel.mServers);
        mServerListView.setAdapter(mServerListAdapter);
        mServerListView.setOnItemClickListener(this);

        //Time to create the dialog
        Builder builder = new Builder(mActivity);
        builder.setTitle(getString(R.string.netplayServers_title));

        builder.setNegativeButton(null, null);
        builder.setPositiveButton(null, null);
        builder.setView(dialogView);

        AlertDialog dialog = builder.create();
        DisplayWrapper.setDialogToResizeWithKeyboard(dialog, dialogView);
        dialog.setCanceledOnTouchOutside(false);
        dialog.setCancelable(false);
        setCancelable(false);

        String deviceName = DeviceUtil.getDeviceName(getContext(), mActivity.getContentResolver());

        final ClientDialogViewModel vm = mViewModel;
        if (vm.mRoomClient == null) {
            vm.mRoomClient = new NetplayRoomClient(mActivity.getApplicationContext(), deviceName, new NetplayRoomClient.OnServerFound() {

                @Override
                public void onValidServerFound(int netplayVersion, int serverId, String serverName, String romMd5) {
                    vm.mMainHandler.post(() -> {
                        NetplayServer entry = new NetplayServer(netplayVersion, serverId, serverName, romMd5);
                        boolean updated = false;
                        for (int i = 0; i < vm.mServers.size(); ++i) {
                            if (vm.mServers.get(i).mServerId == serverId) {
                                vm.mServers.set(i, entry);
                                updated = true;
                                break;
                            }
                        }
                        if (!updated) {
                            vm.mServers.add(entry);
                        }
                        NetplayClientSetupDialog current = vm.mCurrentDialog;
                        if (current != null && current.mServerListAdapter != null) {
                            current.mServerListAdapter.notifyDataSetChanged();
                        }
                    });
                }

                @Override
                public void onServerRemoved(int serverId) {
                    vm.mMainHandler.post(() -> {
                        for (int i = vm.mServers.size() - 1; i >= 0; --i) {
                            if (vm.mServers.get(i).mServerId == serverId) {
                                vm.mServers.remove(i);
                            }
                        }
                        NetplayClientSetupDialog current = vm.mCurrentDialog;
                        if (current != null && current.mServerListAdapter != null) {
                            current.mServerListAdapter.notifyDataSetChanged();
                        }
                        if (vm.mWaiting && vm.mRegisteredServerId == serverId && !vm.mGameStarted) {
                            vm.mWaiting = false;
                            vm.mRegisteredServerId = -1;
                            if (vm.mRelayClientBridge != null) {
                                vm.mRelayClientBridge.stop();
                                vm.mRelayClientBridge = null;
                                Activity act = current != null ? current.getActivity() : null;
                                if (act instanceof OnServerDialogActionListener) {
                                    ((OnServerDialogActionListener) act).attachRelayClientBridge(null);
                                }
                            }
                            if (current != null) {
                                current.applyUiState();
                                Activity act = current.getActivity();
                                if (act != null && !act.isFinishing() && !act.isDestroyed()) {
                                    Notifier.showToast(act, R.string.playerMap_deviceNotConnected);
                                }
                            }
                        }
                    });
                }

                @Override
                public void onServerRegistration(int regId, int player, String videoPlugin, String rspPlugin,
                                                 InetAddress address, int port) {
                    vm.mMainHandler.post(() -> {
                        NetplayClientSetupDialog current = vm.mCurrentDialog;
                        Activity activity = current != null ? current.getActivity() : null;
                        if (activity instanceof OnServerDialogActionListener)
                        {
                            ((OnServerDialogActionListener) activity).connect(regId, player, videoPlugin, rspPlugin, address, port);
                            vm.mWaiting = true;
                            vm.mManualEntry = false;
                            vm.mCodeEntry = false;
                            current.applyUiState();
                        }
                        else
                        {
                            Log.e(TAG, "Activity doesn't implement OnServerDialogActionListener");
                        }
                    });
                }

                @Override
                public void onServerStart() {
                    vm.mGameStarted = true;
                    if (vm.mOnlineNetplayHandler != null) {
                        vm.mOnlineNetplayHandler.disconnect();
                    }
                    vm.mMainHandler.post(() -> {
                        NetplayClientSetupDialog current = vm.mCurrentDialog;
                        Activity activity = current != null ? current.getActivity() : null;
                        if (activity instanceof OnServerDialogActionListener)
                        {
                            ((OnServerDialogActionListener) activity).start();
                        }
                        else
                        {
                            Log.e(TAG, "Activity doesn't implement OnServerDialogActionListener");
                        }
                    });
                }
            });
        }

        cancelButton.setOnClickListener(v -> {
            vm.cleanupResources();
            if (mActivity instanceof OnServerDialogActionListener) {
                ((OnServerDialogActionListener) mActivity).attachRelayClientBridge(null);
                ((OnServerDialogActionListener) mActivity).cancel();
            }
        });

        mEnterIpButton.setOnClickListener(v -> {

            // Turn this button into a connect button when it's pressed
            if (!vm.mManualEntry) {
                vm.mManualEntry = true;
                vm.mCodeEntry = false;
                applyUiState();
            } else {
                vm.mManualEntry = false;
                applyUiState();

                if (vm.mRoomClient != null) {

                    try {
                        String hostnameString = manualIp.getText().toString().trim();
                        String portString = manualPort.getText().toString().trim();

                        if (!TextUtils.isEmpty(hostnameString) && !TextUtils.isEmpty(portString)) {
                            int port = Integer.parseInt(portString);
                            vm.mRoomClient.connectToServer(hostnameString, port);
                        }
                    } catch (NumberFormatException e) {
                        e.printStackTrace();
                    }
                }
            }
        });

        mEnterCodeButton.setOnClickListener(v -> {

            // Turn this button into a connect button when it's pressed
            if (!vm.mCodeEntry) {
                vm.mCodeEntry = true;
                vm.mManualEntry = false;
                applyUiState();
            } else {
                vm.mCodeEntry = false;
                applyUiState();

                if (vm.mRoomClient != null) {

                    try {
                        String codeString = manualCode.getText().toString().trim();

                        if (!TextUtils.isEmpty(codeString)) {
                            long code = Long.parseLong(codeString);
                            final AtomicBoolean handled = new AtomicBoolean(false);
                            final Runnable timeoutRunnable = () -> {
                                if (handled.compareAndSet(false, true)) {
                                    if (vm.mOnlineNetplayHandler != null) {
                                        vm.mOnlineNetplayHandler.disconnect();
                                    }
                                    showToastIfAttached(vm, R.string.netplay_codeNotFound);
                                }
                            };
                            vm.mMainHandler.removeCallbacksAndMessages(null);
                            vm.mMainHandler.postDelayed(timeoutRunnable, 12000);

                            Thread onlineNetplayThread = new Thread(() -> {

                                try {
                                    if (vm.mOnlineNetplayHandler != null) {
                                        vm.mOnlineNetplayHandler.disconnect();
                                    }
                                    // Prefer IPv6 for room lookup / relay + UDP hole punching, falling back to IPv4
                                    List<InetAddress> addresses = OnlineNetplayHandler.resolveOrdered("np.zurita.me", true);
                                    vm.mOnlineNetplayHandler = new OnlineNetplayHandler(addresses,
                                            37520, -1, code,
                                            new OnlineNetplayHandler.OnOnlineNetplayData() {

                                                @Override
                                                public void onInitSessionResponse(boolean success) {
                                                    if (!success && handled.compareAndSet(false, true)) {
                                                        vm.mMainHandler.removeCallbacks(timeoutRunnable);
                                                        showToastIfAttached(vm, R.string.netplay_serverVersionMismatch);
                                                    }
                                                }

                                                @Override
                                                public void onRoomData(InetAddress address, int port) {
                                                    if (!handled.compareAndSet(false, true)) {
                                                        return;
                                                    }
                                                    vm.mMainHandler.removeCallbacks(timeoutRunnable);

                                                    if (vm.mRoomClient != null && address != null && port != -1) {
                                                        vm.mRoomClient.connectToServer(address, port);
                                                    }

                                                    if (port == -1) {
                                                        showToastIfAttached(vm, R.string.netplay_codeNotFound);
                                                    }

                                                    if (vm.mOnlineNetplayHandler != null) {
                                                        vm.mOnlineNetplayHandler.disconnect();
                                                    }
                                                }

                                                @Override
                                                public void onRelayRoomJoined(RelayClientBridge relayBridge) {
                                                    if (!handled.compareAndSet(false, true)) {
                                                        if (relayBridge != null) {
                                                            relayBridge.stop();
                                                        }
                                                        return;
                                                    }
                                                    vm.mMainHandler.removeCallbacks(timeoutRunnable);

                                                    if (relayBridge == null) {
                                                        showToastIfAttached(vm, R.string.netplay_codeNotFound);
                                                        return;
                                                    }
                                                    if (vm.mRelayClientBridge != null) {
                                                        vm.mRelayClientBridge.stop();
                                                    }
                                                    if (relayBridge.start()) {
                                                        vm.mRelayClientBridge = relayBridge;
                                                        NetplayClientSetupDialog current = vm.mCurrentDialog;
                                                        Activity act = current != null ? current.getActivity() : null;
                                                        if (act instanceof OnServerDialogActionListener) {
                                                            ((OnServerDialogActionListener) act).attachRelayClientBridge(relayBridge);
                                                        }
                                                        if (vm.mRoomClient != null) {
                                                            vm.mRoomClient.connectToRelayedServer(
                                                                    RelayProtocol.loopbackIpv4(),
                                                                    relayBridge.getLocalRoomPort(),
                                                                    relayBridge.getLocalGamePort());
                                                        }
                                                    } else {
                                                        relayBridge.stop();
                                                        showToastIfAttached(vm, R.string.netplay_codeNotFound);
                                                    }
                                                }
                                            });

                                    if (!vm.mOnlineNetplayHandler.connectAndGetDataFromCode()
                                            && handled.compareAndSet(false, true)) {
                                        vm.mMainHandler.removeCallbacks(timeoutRunnable);
                                        showToastIfAttached(vm, R.string.netplay_codeNotFound);
                                    }

                                } catch (UnknownHostException e) {
                                    e.printStackTrace();
                                    if (handled.compareAndSet(false, true)) {
                                        vm.mMainHandler.removeCallbacks(timeoutRunnable);
                                        showToastIfAttached(vm, R.string.netplay_codeNotFound);
                                    }
                                }
                            });
                            onlineNetplayThread.setDaemon(true);
                            onlineNetplayThread.start();
                        }
                    } catch (NumberFormatException e) {
                        e.printStackTrace();
                        Notifier.showToast(mActivity, R.string.netplay_codeNotFound);
                    }
                }
            }
        });

        return dialog;
    }

    private void applyUiState()
    {
        if (mViewModel == null || mLinearLayoutWaiting == null) {
            return;
        }
        if (mViewModel.mWaiting) {
            mLinearLayoutWaiting.setVisibility(View.VISIBLE);
            mServerListView.setVisibility(View.GONE);
            mLinearLayoutManualEntry.setVisibility(View.GONE);
            mLinearLayoutCodeEntry.setVisibility(View.GONE);
            mEnterIpButton.setVisibility(View.GONE);
            mEnterCodeButton.setVisibility(View.GONE);
        } else {
            mLinearLayoutWaiting.setVisibility(View.GONE);
            if (mViewModel.mManualEntry) {
                mLinearLayoutManualEntry.setVisibility(View.VISIBLE);
                mServerListView.setVisibility(View.GONE);
                mLinearLayoutCodeEntry.setVisibility(View.GONE);
                mEnterIpButton.setVisibility(View.VISIBLE);
                mEnterIpButton.setText(R.string.netplay_connect);
                mEnterCodeButton.setVisibility(View.GONE);
            } else if (mViewModel.mCodeEntry) {
                mLinearLayoutCodeEntry.setVisibility(View.VISIBLE);
                mServerListView.setVisibility(View.GONE);
                mLinearLayoutManualEntry.setVisibility(View.GONE);
                mEnterIpButton.setVisibility(View.GONE);
                mEnterCodeButton.setVisibility(View.VISIBLE);
                mEnterCodeButton.setText(R.string.netplay_connect);
            } else {
                mServerListView.setVisibility(View.VISIBLE);
                mLinearLayoutManualEntry.setVisibility(View.GONE);
                mLinearLayoutCodeEntry.setVisibility(View.GONE);
                mEnterIpButton.setVisibility(View.VISIBLE);
                mEnterIpButton.setText(R.string.netplay_enterIp);
                mEnterCodeButton.setVisibility(View.VISIBLE);
                mEnterCodeButton.setText(R.string.netplay_enterCode);
            }
        }
    }

    private static void showToastIfAttached(ClientDialogViewModel vm, int resId)
    {
        vm.mMainHandler.post(() -> {
            NetplayClientSetupDialog current = vm.mCurrentDialog;
            Activity activity = current != null ? current.getActivity() : null;
            if (activity != null && !activity.isFinishing() && !activity.isDestroyed()) {
                Notifier.showToast(activity, resId);
            }
        });
    }

    /**
     * Called when CoreService fails to establish the netplay TCP/UDP core connection
     * after room registration succeeded. Leave the room cleanly and return to server selection
     * instead of silently hanging until the host presses Start.
     */
    public void onConnectionFailed()
    {
        final ClientDialogViewModel vm = mViewModel;
        if (vm == null || vm.mGameStarted) {
            return;
        }
        int failedServerId = vm.mRegisteredServerId;
        vm.mWaiting = false;
        vm.mRegisteredServerId = -1;

        if (vm.mRoomClient != null && failedServerId != -1) {
            vm.mRoomClient.leaveRegisteredServer(failedServerId);
        }
        if (vm.mRelayClientBridge != null) {
            vm.mRelayClientBridge.stop();
            vm.mRelayClientBridge = null;
            if (mActivity instanceof OnServerDialogActionListener) {
                ((OnServerDialogActionListener) mActivity).attachRelayClientBridge(null);
            }
        }

        applyUiState();
        if (mActivity != null && !mActivity.isFinishing() && !mActivity.isDestroyed()) {
            Notifier.showToast(mActivity, R.string.playerMap_deviceNotConnected);
        }
    }

    @Override
    public void onDestroyView()
    {
        if (mViewModel != null && mViewModel.mCurrentDialog == this) {
            mViewModel.mCurrentDialog = null;
        }
        super.onDestroyView();
    }

    @Override
    public void onDestroy()
    {
        boolean changingConfigs = mActivity != null && mActivity.isChangingConfigurations();
        if (!changingConfigs && mViewModel != null) {
            mViewModel.cleanupResources();
            if (!mViewModel.mGameStarted && mActivity instanceof OnServerDialogActionListener) {
                ((OnServerDialogActionListener) mActivity).attachRelayClientBridge(null);
            }
        }
        super.onDestroy();
    }

    @Override
    public void onItemClick(AdapterView<?> parent, View view, int position, long id) {
        if (mViewModel == null || position < 0 || position >= mViewModel.mServers.size()) {
            return;
        }
        NetplayServer selected = mViewModel.mServers.get(position);
        if (selected.mNetplayVersion == NetplayRoomClientHandler.NETPLAY_VERSION) {
            if (selected.mRomMd5.equals(mRomMd5)) {
                mViewModel.mRegisteredServerId = selected.mServerId;
                mViewModel.mRoomClient.registerServer(selected.mServerId);
            } else {
                Notifier.showToast(mActivity, R.string.netplay_romMd5Mismatch);
            }
        } else {
            Notifier.showToast(mActivity, R.string.netplay_serverVersionMismatch);
        }
    }

    static class NetplayServer implements Comparable<NetplayServer>
    {
        private final int mNetplayVersion;
        private final int mServerId;
        private final String mServerName;
        private final String mRomMd5;

        NetplayServer(int netplayVersion, int serverId, String serverName, String romMd5)
        {
            mNetplayVersion = netplayVersion;
            mServerId = serverId;
            mServerName = serverName;
            mRomMd5 = romMd5;
        }

        @Override
        public int compareTo(NetplayServer other) {
            return toString().compareTo(other.toString());
        }

        @Override
        @NonNull
        public String toString() {
            return "" + "version=" + mNetplayVersion + " id=" + mServerId + ": " + mServerName + " md5=" + mRomMd5;
        }
    }

    private static class ServerListAdapter extends ArrayAdapter<NetplayServer>
    {
        private static final int RESID = R.layout.list_single_text;

        ServerListAdapter(Context context, List<NetplayServer> servers )
        {
            super(context, RESID, servers);
        }

        @Override
        public @NonNull View getView(int position, @Nullable View convertView,
                                     @NonNull ViewGroup parent)
        {
            Context context = getContext();
            LayoutInflater inflater = (LayoutInflater) context
                    .getSystemService( Context.LAYOUT_INFLATER_SERVICE );
            View view = convertView;
            if( view == null )
                view = inflater.inflate( RESID, null );

            NetplayServer item = getItem( position );
            if( item != null )
            {
                TextView text1 = view.findViewById( R.id.text1 );
                String server = item.mServerName;
                text1.setText(server);
            }
            return view;
        }
    }
}
