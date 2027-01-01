package paulscode.android.mupen64plusae.netplay.room;

import android.app.Activity;
import android.app.Dialog;
import android.content.Context;
import android.graphics.Typeface;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.text.InputType;
import android.text.SpannableString;
import android.text.TextUtils;
import android.text.style.StyleSpan;
import android.text.style.UnderlineSpan;
import android.util.Log;
import android.view.LayoutInflater;
import android.view.View;
import android.view.ViewGroup;
import android.view.Window;
import android.widget.ArrayAdapter;
import android.widget.Button;
import android.widget.EditText;
import android.widget.LinearLayout;
import android.widget.ListView;
import android.widget.RelativeLayout;
import android.widget.TextView;

import androidx.annotation.NonNull;
import androidx.annotation.Nullable;
import androidx.appcompat.app.AlertDialog;
import androidx.appcompat.app.AlertDialog.Builder;
import androidx.fragment.app.DialogFragment;

import paulscode.android.mupen64plusae.R;

import java.net.Inet4Address;
import java.net.Inet6Address;
import java.net.InetAddress;
import java.net.UnknownHostException;
import java.util.ArrayList;
import java.util.List;
import java.util.ListIterator;
import java.util.Locale;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;

import paulscode.android.mupen64plusae.persistent.AppData;
import paulscode.android.mupen64plusae.persistent.GlobalPrefs;
import paulscode.android.mupen64plusae.util.DeviceUtil;
import paulscode.android.mupen64plusae.util.DisplayWrapper;
import paulscode.android.mupen64plusae.util.Notifier;

public class NetplayServerSetupDialog extends DialogFragment
{
    static final String TAG = "NpServerSetupDialog";

    public interface OnClientDialogActionListener {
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
         * Called when emulation is started
         */
        void start();

        /**
         * Called when netplay is cancelled
         */
        void cancel();

        /**
         * Called when we want to use port forwarding in the router to map the room port
         * as well as whatever port the netplay server is using
         * @param roomPort Port number being used by the room
         */
        void mapPorts(int roomPort);

        /**
         * Attach (or detach with null) the host's relay + UDP hole-punching bridge so its
         * lifecycle is managed by NetplayService for the duration of gameplay.
         */
        void attachRelayHostBridge(RelayHostBridge bridge);
    }

    private static final String ROM_MD5 = "ROM_MD5";
    private static final String VIDEO_PLUGIN = "VIDEO_PLUGIN";
    private static final String RSP_PLUGIN = "RSP_PLUGIN";
    private static final String SERVER_PORT = "SERVER_PORT";

    private ClientListAdapter mServerListAdapter = null;

    private final ArrayList<NetplayClient> mClients = new ArrayList<>();

    private NetplayRoomServer mNetplayRoomService = null;

    private OnlineNetplayHandler mOnlineNetplayHandler = null;
    private volatile RelayHostBridge mRelayHostBridge = null;
    private volatile boolean mCodeFetchInProgress = false;

    private String mNetplayCode = "";

    private Button mGetCodeButton;
    private Button mAdvancedButton;
    private LinearLayout mServerLayout;
    private EditText mCodeTextView;
    private RelativeLayout mCodeLayout;

    // Activity holding this fragment
    private Activity mActivity;

    private boolean mShowingAdvanced = false;
    private boolean mShowingCode = false;
    private volatile boolean mGameStarted = false;
    private volatile boolean mCancelled = false;
    private int mLocalServerPort = -1;
    private final CountDownLatch mRoomCodeLatch = new CountDownLatch(1);

    private final Handler mHandler = new Handler(Looper.getMainLooper());
    /**
     *
     * @return A cheat dialog
     */
    public static NetplayServerSetupDialog newInstance(String romMd5, String videoPlugin, String rspPlugin, int serverPort)
    {
        NetplayServerSetupDialog frag = new NetplayServerSetupDialog();
        Bundle args = new Bundle();
        args.putString(ROM_MD5, romMd5);
        args.putString(VIDEO_PLUGIN, videoPlugin);
        args.putString(RSP_PLUGIN, rspPlugin);
        args.putInt(SERVER_PORT, serverPort);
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

        mActivity = requireActivity();

        final String romMd5 = args.getString(ROM_MD5);
        final String videoPlugin = args.getString(VIDEO_PLUGIN);
        final String rspPlugin = args.getString(RSP_PLUGIN);

        final int serverPort = getArguments().getInt(SERVER_PORT);
        mLocalServerPort = serverPort;

        View dialogView = View.inflate(mActivity, R.layout.netplay_server_setup_dialog, null);

        ListView serverListView = dialogView.findViewById(R.id.clientList);
        Button startButton = dialogView.findViewById(R.id.buttonStart);

        mServerListAdapter = new ClientListAdapter(mActivity, mClients);
        serverListView.setAdapter(mServerListAdapter);

        Button cancelButton = dialogView.findViewById(R.id.buttonCancel);
        mGetCodeButton = dialogView.findViewById(R.id.buttonGetCode);
        mAdvancedButton = dialogView.findViewById(R.id.buttonAdvanced);

        mServerLayout = dialogView.findViewById(R.id.serverLayout);
        mCodeLayout = dialogView.findViewById(R.id.codeLayout);
        mCodeTextView = dialogView.findViewById(R.id.textCodeValue);
        mCodeTextView.setText(mNetplayCode);
        mCodeTextView.setInputType(InputType.TYPE_NULL);
        mCodeTextView.setTextIsSelectable(true);
        mCodeTextView.setKeyListener(null);

        mServerLayout.setVisibility(mShowingAdvanced ? View.VISIBLE : View.GONE);
        mAdvancedButton.setVisibility(mShowingAdvanced ? View.GONE : View.VISIBLE);
        mCodeLayout.setVisibility(mShowingCode ? View.VISIBLE : View.GONE);
        mGetCodeButton.setVisibility(mShowingCode ? View.GONE : View.VISIBLE);

        TextView serverAddress = dialogView.findViewById(R.id.textHostAddress);
        TextView port1 = dialogView.findViewById(R.id.textPort1);
        TextView port2 = dialogView.findViewById(R.id.textPort2);

        //Time to create the dialog
        Builder builder = new Builder(mActivity);
        builder.setNegativeButton(null, null);
        builder.setPositiveButton(null, null);
        builder.setView(dialogView);

        AlertDialog dialog = builder.create();
        DisplayWrapper.setDialogToResizeWithKeyboard(dialog, dialogView);
        dialog.setCanceledOnTouchOutside(false);
        dialog.setCancelable(false);
        setCancelable(false);

        cancelButton.setOnClickListener(v -> {
            cleanupOnCancel();
            if (mActivity instanceof OnClientDialogActionListener) {
                ((OnClientDialogActionListener) mActivity).cancel();
            } else {
                Log.e(TAG, "Invalid activity, expected OnClientDialogActionListener");
            }
        });

        InetAddress address = DeviceUtil.getPreferredLanAddress(mActivity, true);

        if (address != null) {
            String serverInfoText = "" + address.getHostAddress();

            SpannableString spanString = new SpannableString(serverInfoText);
            spanString.setSpan(new UnderlineSpan(), 0, spanString.length(), 0);
            spanString.setSpan(new StyleSpan(Typeface.ITALIC), 0, spanString.length(), 0);

            serverAddress.setText(spanString);
        }

        String deviceName = DeviceUtil.getDeviceName(getContext(), mActivity.getContentResolver());

        // Add ourselves
        if (mClients.size() == 0) {
            mClients.add(new NetplayClient(1, deviceName));
            mServerListAdapter.notifyDataSetChanged();

            mNetplayRoomService = new NetplayRoomServer(mActivity.getApplicationContext(),
                    deviceName, romMd5, videoPlugin, rspPlugin, serverPort,
                    new NetplayRoomServer.OnClientFound() {
                        @Override
                        public void onClientRegistration(int playerNumber, String deviceName) {
                            try {
                                mActivity.runOnUiThread(() -> {
                                    mClients.add(new NetplayClient(playerNumber, deviceName));
                                    mServerListAdapter.notifyDataSetChanged();
                                });
                            } catch (IllegalStateException e) {
                                e.printStackTrace();
                            }
                        }

                        @Override
                        public void onClienLeave(int playerNumber) {
                            try {

                                mActivity.runOnUiThread(() -> {
                                    ListIterator<NetplayClient> iter = mClients.listIterator();
                                    while(iter.hasNext()){
                                        if(iter.next().mPlayerNumer == playerNumber){
                                            iter.remove();
                                        }
                                    }
                                    mServerListAdapter.notifyDataSetChanged();
                                });
                            } catch (IllegalStateException e) {
                                e.printStackTrace();
                            }
                        }

                        @Override
                        public void onRoomCode(long roomCode) {
                            deliverRoomCode(roomCode);
                        }
                    });

            int registrationId = mNetplayRoomService.registerPlayerOne();

            if (mActivity instanceof OnClientDialogActionListener) {
                // Player 1 runs on the same device as the local server, so always connect via loopback
                // to avoid interface-selection or Wi-Fi drop failures.
                try {
                    InetAddress loopback = InetAddress.getByAddress(new byte[]{127, 0, 0, 1});
                    OnClientDialogActionListener listener = (OnClientDialogActionListener)mActivity;
                    listener.connect(registrationId, 1, videoPlugin, rspPlugin, loopback, serverPort);
                } catch (UnknownHostException e) {
                    e.printStackTrace();
                }
            } else {
                Log.e(TAG, "Invalid activity, expected OnClientDialogActionListener");
            }
        }

        if (mNetplayRoomService != null) {
            AppData appData = new AppData(mActivity);
            GlobalPrefs globalPrefs = new GlobalPrefs(mActivity, appData);

            int port = globalPrefs.useUpnpToMapNetplayPorts ? mNetplayRoomService.getServerPort() : globalPrefs.netplayRoomTcpPort;
            SpannableString port1SpanString = new SpannableString(String.format(Locale.getDefault(), "%d", port));
            port1SpanString.setSpan(new UnderlineSpan(), 0, port1SpanString.length(), 0);
            port1SpanString.setSpan(new StyleSpan(Typeface.ITALIC), 0, port1SpanString.length(), 0);

            port1.setText(port1SpanString);
        }

        SpannableString port2SpanString = new SpannableString(String.format(Locale.getDefault(), "%d", serverPort));
        port2SpanString.setSpan(new UnderlineSpan(), 0, port2SpanString.length(), 0);
        port2SpanString.setSpan(new StyleSpan(Typeface.ITALIC), 0, port2SpanString.length(), 0);
        port2.setText(port2SpanString);

        startButton.setOnClickListener(v -> {
            if (mActivity instanceof OnClientDialogActionListener) {
                mGameStarted = true;
                mHandler.removeCallbacksAndMessages(null);
                OnClientDialogActionListener listener = (OnClientDialogActionListener)mActivity;
                if (mNetplayRoomService != null) {
                    mNetplayRoomService.start();
                }

                if (mRelayHostBridge != null) {
                    mRelayHostBridge.notifyGameStartedAsync();
                } else if (mOnlineNetplayHandler != null) {
                    mOnlineNetplayHandler.notifyGameStartedAsync();
                }
                listener.start();
            } else {
                Log.e(TAG, "Invalid activity, expected OnClientDialogActionListener");
            }
        });

        mGetCodeButton.setOnClickListener(v -> {
            if (mActivity instanceof OnClientDialogActionListener) {
                OnClientDialogActionListener listener = (OnClientDialogActionListener)mActivity;
                listener.mapPorts(mNetplayRoomService.getServerPort());

                // Show an error if it takes too long to get a code
                mHandler.postDelayed(() -> {
                    if (TextUtils.isEmpty(mNetplayCode)) {
                        Notifier.showToast(mActivity, R.string.netplay_codeRetrieveFailure);
                    }
                }, 20000);

            } else {
                Log.e(TAG, "Invalid activity, expected OnClientDialogActionListener");
            }
        });

        mAdvancedButton.setOnClickListener(v -> {
            mShowingAdvanced = true;
            mServerLayout.setVisibility(View.VISIBLE);
            mAdvancedButton.setVisibility(View.GONE);
        });

        dialog.getWindow().requestFeature(Window.FEATURE_NO_TITLE);

        return dialog;
    }

    static class NetplayClient implements Comparable<NetplayClient>
    {
        private final int mPlayerNumer;
        private final String mPlayerName;

        NetplayClient(int playerNumber, String playerName)
        {
            mPlayerNumer = playerNumber;
            mPlayerName = playerName;
        }

        @Override
        public int compareTo(NetplayClient other) {
            return toString().compareTo(other.toString());
        }

        @Override
        @NonNull
        public String toString() {
            return "" + mPlayerNumer + ": " + mPlayerName;
        }
    }

    private static class ClientListAdapter extends ArrayAdapter<NetplayClient>
    {
        private static final int RESID = R.layout.list_single_text;

        ClientListAdapter(Context context, List<NetplayClient> clients)
        {
            super(context, RESID, clients);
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

            NetplayClient item = getItem( position );
            if( item != null )
            {
                TextView text1 = view.findViewById( R.id.text1 );
                String player = item.mPlayerNumer + ": " + item.mPlayerName;
                text1.setText(player);
            }
            return view;
        }
    }

    private void deliverRoomCode(long roomCode)
    {
        mShowingCode = true;
        mRoomCodeLatch.countDown();

        mActivity.runOnUiThread(() -> {
            mCodeLayout.setVisibility(View.VISIBLE);

            if (TextUtils.isEmpty(mNetplayCode)) {
                mNetplayCode += roomCode;
            }
            mCodeTextView.setText(mNetplayCode);
            mGetCodeButton.setVisibility(View.GONE);
        });

        Log.i(TAG, "Received room code: " + roomCode);
    }

    /**
     * Callback when UPnP/NAT-PMP port mapping finishes (or reports -1 if unavailable).
     * Automatically executes a 3-stage waterfall:
     *   1. Direct IPv4 (if UPnP/NAT-PMP or manual ports were provided)
     *   2. Direct IPv6 (if a global unicast IPv6 address is present)
     *   3. np-room-manager Relay + automatic UDP hole-punching upgrade
     */
    public void onUpnpPortsObtained(int tcpPort1, int tcpPort2, int udpPort2)
    {
        Log.i(TAG, "Port mapping callback: " + tcpPort1 + " " + tcpPort2 + " " + udpPort2);

        if (mCodeFetchInProgress || mRoomCodeLatch.getCount() == 0 || mCancelled || mGameStarted) {
            return;
        }
        mCodeFetchInProgress = true;

        Thread onlineNetplayThread = new Thread(() -> {
            try {
                List<InetAddress> allAddresses = OnlineNetplayHandler.resolveOrdered("np.zurita.me", false);
                int localRoomPort = mNetplayRoomService != null ? mNetplayRoomService.getServerPort() : tcpPort1;
                int localGamePort = mLocalServerPort > 0 ? mLocalServerPort : tcpPort2;

                // Build ordered direct-connect candidates: IPv4 only if UPnP/NAT-PMP mapped,
                // IPv6 only if device has a global unicast IPv6 address.
                List<InetAddress> directCandidates = new ArrayList<>();
                boolean hasGlobalIpv6 = DeviceUtil.hasGlobalIpv6Address(mActivity);
                for (InetAddress addr : allAddresses) {
                    if (addr instanceof Inet4Address && tcpPort1 > 0) {
                        directCandidates.add(addr);
                    } else if (addr instanceof Inet6Address && hasGlobalIpv6 && localRoomPort > 0) {
                        directCandidates.add(addr);
                    }
                }

                final boolean[] versionMismatch = new boolean[] { false };

                // Stages 1 & 2: Direct IPv4 / Direct IPv6 reverse-reachability registration
                for (InetAddress candidate : directCandidates) {
                    if (mCancelled || mGameStarted || mRoomCodeLatch.getCount() == 0 || versionMismatch[0]) {
                        break;
                    }
                    boolean isIpv6 = candidate instanceof Inet6Address;
                    int candidateRoomPort = isIpv6 ? localRoomPort : tcpPort1;
                    int candidateGamePort = isIpv6 ? localGamePort : tcpPort2;
                    Log.i(TAG, "Attempting direct room registration via " + candidate.getHostAddress()
                            + " (roomPort=" + candidateRoomPort + ", gamePort=" + candidateGamePort + ")");

                    if (mNetplayRoomService != null && candidateGamePort > 0) {
                        mNetplayRoomService.updateServerPort(candidateGamePort);
                    }

                    OnlineNetplayHandler handler = new OnlineNetplayHandler(candidate,
                            37520, candidateRoomPort, -1,
                            new OnlineNetplayHandler.OnOnlineNetplayData() {
                                @Override
                                public void onInitSessionResponse(boolean success) {
                                    if (!success) {
                                        versionMismatch[0] = true;
                                        mActivity.runOnUiThread(() -> Notifier.showToast(mActivity, R.string.netplay_serverVersionMismatch));
                                    }
                                }

                                @Override
                                public void onRoomData(InetAddress address1, int port) {
                                    // Nothing to do here
                                }
                            });
                    mOnlineNetplayHandler = handler;

                    if (!handler.connectAndRequestCode()) {
                        handler.disconnect();
                        if (mOnlineNetplayHandler == handler) {
                            mOnlineNetplayHandler = null;
                        }
                        if (versionMismatch[0]) {
                            break;
                        }
                        continue;
                    }

                    try {
                        if (mRoomCodeLatch.await(3500, TimeUnit.MILLISECONDS)) {
                            break;
                        }
                    } catch (InterruptedException e) {
                        Thread.currentThread().interrupt();
                        break;
                    }

                    if (mRoomCodeLatch.getCount() > 0 && !mCancelled && !mGameStarted) {
                        Log.w(TAG, "Direct reverse-connect did not complete via " + candidate.getHostAddress());
                        handler.disconnect();
                        if (mOnlineNetplayHandler == handler) {
                            mOnlineNetplayHandler = null;
                        }
                    }
                }

                // Stage 3: Automatic fallback to np-room-manager Relay + UDP hole punching
                if (mRoomCodeLatch.getCount() > 0 && !mCancelled && !mGameStarted && !versionMismatch[0]) {
                    Log.i(TAG, "Direct registration unavailable; falling back to relay + UDP hole punching");

                    if (mNetplayRoomService != null && localGamePort > 0) {
                        mNetplayRoomService.updateServerPort(localGamePort);
                    }

                    RelayHostBridge relayBridge = new RelayHostBridge(
                            allAddresses, 37520, localRoomPort, localGamePort);
                    mRelayHostBridge = relayBridge;
                    if (mActivity instanceof OnClientDialogActionListener) {
                        ((OnClientDialogActionListener) mActivity).attachRelayHostBridge(relayBridge);
                    }

                    boolean started = relayBridge.start(new RelayHostBridge.Callback() {
                        @Override
                        public void onVersionMismatch() {
                            versionMismatch[0] = true;
                            mActivity.runOnUiThread(() -> Notifier.showToast(mActivity, R.string.netplay_serverVersionMismatch));
                        }

                        @Override
                        public void onRoomCode(long roomCode) {
                            deliverRoomCode(roomCode);
                        }

                        @Override
                        public void onDisconnected() {
                            Log.i(TAG, "Relay host bridge disconnected");
                        }
                    });

                    if (!started) {
                        if (mRelayHostBridge == relayBridge) {
                            mRelayHostBridge = null;
                        }
                        if (mActivity instanceof OnClientDialogActionListener) {
                            ((OnClientDialogActionListener) mActivity).attachRelayHostBridge(null);
                        }
                        if (!versionMismatch[0] && !mCancelled) {
                            mActivity.runOnUiThread(() -> Notifier.showToast(mActivity, R.string.netplay_codeRetrieveFailure));
                        }
                    }
                }

            } catch (UnknownHostException e) {
                e.printStackTrace();
                if (!mCancelled) {
                    mActivity.runOnUiThread(() -> Notifier.showToast(mActivity, R.string.netplay_codeRetrieveFailure));
                }
            } finally {
                mCodeFetchInProgress = false;
            }
        });
        onlineNetplayThread.setDaemon(true);
        onlineNetplayThread.start();
    }

    private void cleanupOnCancel()
    {
        mCancelled = true;
        mRoomCodeLatch.countDown();
        mHandler.removeCallbacksAndMessages(null);
        if (mNetplayRoomService != null) {
            mNetplayRoomService.stopServer(true);
            mNetplayRoomService = null;
        }
        if (mOnlineNetplayHandler != null) {
            mOnlineNetplayHandler.disconnect();
            mOnlineNetplayHandler = null;
        }
        if (mRelayHostBridge != null) {
            mRelayHostBridge.stop();
            mRelayHostBridge = null;
            if (mActivity instanceof OnClientDialogActionListener) {
                ((OnClientDialogActionListener) mActivity).attachRelayHostBridge(null);
            }
        }
    }

    @Override
    public void onDestroy()
    {
        mHandler.removeCallbacksAndMessages(null);
        if (!mGameStarted) {
            cleanupOnCancel();
        }
        super.onDestroy();
    }
}
