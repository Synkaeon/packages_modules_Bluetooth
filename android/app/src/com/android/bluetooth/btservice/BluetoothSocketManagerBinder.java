/*
 * Copyright (C) 2012 The Android Open Source Project
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

package com.android.bluetooth.btservice;

import static android.Manifest.permission.BLUETOOTH_PRIVILEGED;

import android.annotation.NonNull;
import android.bluetooth.BluetoothAdapter;
import android.bluetooth.BluetoothDevice;
import android.bluetooth.BluetoothSocket;
import android.bluetooth.BluetoothSocketSettings;
import android.bluetooth.IBluetoothSocketManager;
import android.content.AttributionSource;
import android.content.pm.ApplicationInfo;
import android.content.pm.PackageManager;
import android.os.Binder;
import android.os.ParcelFileDescriptor;
import android.os.ParcelUuid;
import android.os.UserHandle;
import android.util.Log;

import com.android.bluetooth.BluetoothStatsLog;
import com.android.bluetooth.PermissionUtil;
import com.android.bluetooth.Util;
import com.android.bluetooth.metrics.MetricsLogger;

class BluetoothSocketManagerBinder extends IBluetoothSocketManager.Stub {
    private static final String TAG = BluetoothSocketManagerBinder.class.getSimpleName();

    private static final int INVALID_FD = -1;

    private static final int AACP_PSM = 0x1001;
    private static final int AACP_TAP = 0x11000;
    private static final int SECURE = 3; // BTSOCK_FLAG_ENCRYPT | BTSOCK_FLAG_AUTH

    // Only the native socket dispatcher may select LE CoC. See bt_sock.h.
    private static final int LE_COC = 1 << 5;
    private static final int L2CAP_TAP = 1 << 27;
    private static final int L2CAP_PREEMPTIBLE = 1 << 28;
    private static final int RFCOMM_HEAD_TRACKER = 1 << 29;
    private static final int RFCOMM_PREEMPTIBLE = 1 << 30;
    private static final int PRIVATE_FLAGS =
            LE_COC | L2CAP_TAP | L2CAP_PREEMPTIBLE | RFCOMM_HEAD_TRACKER | RFCOMM_PREEMPTIBLE;
    // BluetoothSocket uses port -1 for SDP.
    private static final int RFCOMM_SDP_PORT = -1;
    private static final int NO_SDP = 1 << 2;
    private static final ParcelUuid HEAD_TRACKER_UUID =
            ParcelUuid.fromString("b09d868f-176c-43b2-9510-320f490e91c6");
    private static final ParcelUuid CONTROL_UUID =
            ParcelUuid.fromString("2e73a4ad-332d-41fc-90e2-16bef06523f2");
    private static final ParcelUuid LEGACY_UUID =
            ParcelUuid.fromString("00001102-0000-1000-8000-00805f9b34fd");
    private static final ParcelUuid SERIAL_UUID =
            ParcelUuid.fromString("00001101-0000-1000-8000-00805f9b34fb");
    private static final ParcelUuid AACP_UUID =
            ParcelUuid.fromString("74ec2172-0bad-4d01-8f77-997b2be0722a");
    private static final ParcelUuid EMPTY_UUID =
            ParcelUuid.fromString("00000000-0000-0000-0000-000000000000");
    private static final String BT_HELPER_PACKAGE = "com.android.bluetooth.bthelper";

    private AdapterService mService;

    BluetoothSocketManagerBinder(AdapterService service) {
        mService = service;
    }

    void cleanUp() {
        mService = null;
    }

    @Override
    public ParcelFileDescriptor connectSocket(
            @NonNull BluetoothDevice device,
            int type,
            @NonNull ParcelUuid uuid,
            int port,
            int flag,
            @NonNull AttributionSource source) {
        enforceActiveUser();

        if (!PermissionUtil.enforceConnectForPreflight(mService, source)) {
            return null;
        }
        if (port == AACP_TAP) {
            if (type != BluetoothSocket.TYPE_L2CAP
                    || (!EMPTY_UUID.equals(uuid) && !AACP_UUID.equals(uuid))) {
                return null;
            }
            return connectTap(device, uuid, flag);
        }
        if (invalidPort(type, port, false)) {
            return null;
        }

        int flags;
        if (HEAD_TRACKER_UUID.equals(uuid)) {
            if (type != BluetoothSocket.TYPE_RFCOMM
                    || port != RFCOMM_SDP_PORT
                    || (flag & (SECURE | NO_SDP)) != SECURE
                    || !callerIsBtHelper()
                    || mService.getBondState(device) != BluetoothDevice.BOND_BONDED) {
                return null;
            }
            uuid = CONTROL_UUID;
            flags = (flag & ~PRIVATE_FLAGS) | RFCOMM_HEAD_TRACKER;
        } else {
            flags =
                    clientSocketFlags(
                            type, uuid, port, flag, BluetoothSocketSettings.DATA_PATH_NO_OFFLOAD);
        }

        String brEdrAddress = mService.getBrEdrAddress(device);
        String leDeviceAddr = device.getAddress();

        if (type == BluetoothSocket.TYPE_LE) {
            leDeviceAddr = mService.getIdentityAddress(device.getAddress());
            if (leDeviceAddr == null) {
                leDeviceAddr = device.getAddress();
            }
        }

        if (type == BluetoothSocket.TYPE_RFCOMM) {
            logRfcommConnectStartEvent(device);
        }

        Log.i(
                TAG,
                ("connectSocket: device=" + device + ", type=" + type + ", uuid=" + uuid)
                        + (", port=" + port + ", from " + Util.getUidPidString()));

        return marshalFd(
                mService.getNative()
                        .connectSocket(
                                Util.getBytesFromAddress(
                                        type == BluetoothSocket.TYPE_LE
                                                ? leDeviceAddr
                                                : brEdrAddress),
                                type,
                                Util.uuidToByteArray(uuid),
                                port,
                                flags,
                                Binder.getCallingUid(),
                                0,
                                "",
                                0,
                                0,
                                0));
    }

    @Override
    public ParcelFileDescriptor connectSocketWithOffload(
            @NonNull BluetoothDevice device,
            int type,
            @NonNull ParcelUuid uuid,
            int port,
            int flag,
            int dataPath,
            @NonNull String socketName,
            long hubId,
            long endpointId,
            int maximumPacketSize,
            @NonNull AttributionSource source) {
        enforceActiveUser();

        if (HEAD_TRACKER_UUID.equals(uuid)
                || invalidPort(type, port, false)
                || !PermissionUtil.enforceConnectForPreflight(mService, source)) {
            return null;
        }

        if (dataPath != BluetoothSocketSettings.DATA_PATH_NO_OFFLOAD) {
            mService.enforceCallingOrSelfPermission(BLUETOOTH_PRIVILEGED, null);
            enforceSocketOffloadSupport(type);
        }

        String brEdrAddress = mService.getBrEdrAddress(device);

        if (type == BluetoothSocket.TYPE_RFCOMM) {
            logRfcommConnectStartEvent(device);
        }

        Log.i(
                TAG,
                ("connectSocketWithOffload:" + " device=" + device + " type=" + type)
                        + (" uuid=" + uuid + " port=" + port + " from " + Util.getUidPidString())
                        + (" dataPath=" + dataPath + " socketName=" + socketName)
                        + (" hubId=" + hubId + " endpointId=" + endpointId)
                        + (" maximumPacketSize=" + maximumPacketSize));

        return marshalFd(
                mService.getNative()
                        .connectSocket(
                                Util.getBytesFromAddress(
                                        type == BluetoothSocket.TYPE_LE
                                                ? device.getAddress()
                                                : brEdrAddress),
                                type,
                                Util.uuidToByteArray(uuid),
                                port,
                                clientSocketFlags(type, uuid, port, flag, dataPath),
                                Binder.getCallingUid(),
                                dataPath,
                                socketName,
                                hubId,
                                endpointId,
                                maximumPacketSize));
    }

    @Override
    public ParcelFileDescriptor createSocketChannel(
            int type,
            @NonNull String serviceName,
            @NonNull ParcelUuid uuid,
            int port,
            int flag,
            @NonNull AttributionSource source) {
        enforceActiveUser();

        if (HEAD_TRACKER_UUID.equals(uuid)
                || invalidPort(type, port, true)
                || !PermissionUtil.enforceConnectForPreflight(mService, source)) {
            return null;
        }

        if ((type == BluetoothSocket.TYPE_LE && !PermissionUtil.callerHasPrivileged(mService))) {
            // for non privileged app, ignore the input LE CoC Psm
            port = BluetoothAdapter.SOCKET_CHANNEL_AUTO_STATIC_NO_SDP;
        }

        Log.i(
                TAG,
                ("createSocketChannel: type=" + type + ", serviceName=" + serviceName)
                        + (", uuid=" + uuid + ", port=" + port)
                        + (", from " + Util.getUidPidString()));

        return marshalFd(
                mService.getNative()
                        .createSocketChannel(
                                type,
                                serviceName,
                                Util.uuidToByteArray(uuid),
                                port,
                                flag & ~PRIVATE_FLAGS,
                                Binder.getCallingUid(),
                                0,
                                "",
                                0,
                                0,
                                0));
    }

    @Override
    public ParcelFileDescriptor createSocketChannelWithOffload(
            int type,
            @NonNull String serviceName,
            @NonNull ParcelUuid uuid,
            int port,
            int flag,
            int dataPath,
            @NonNull String socketName,
            long hubId,
            long endpointId,
            int maximumPacketSize,
            @NonNull AttributionSource source) {
        enforceActiveUser();

        if (HEAD_TRACKER_UUID.equals(uuid)
                || invalidPort(type, port, true)
                || !PermissionUtil.enforceConnectForPreflight(mService, source)) {
            return null;
        }

        if (dataPath != BluetoothSocketSettings.DATA_PATH_NO_OFFLOAD) {
            mService.enforceCallingOrSelfPermission(BLUETOOTH_PRIVILEGED, null);
            enforceSocketOffloadSupport(type);
        }

        if ((type == BluetoothSocket.TYPE_LE && !PermissionUtil.callerHasPrivileged(mService))) {
            // for non privileged app, ignore the input LE CoC Psm
            port = BluetoothAdapter.SOCKET_CHANNEL_AUTO_STATIC_NO_SDP;
        }

        Log.i(
                TAG,
                ("createSocketChannelWithOffload: type=" + type + ", serviceName=" + serviceName)
                        + (", uuid=" + uuid + ", port=" + port + ", from " + Util.getUidPidString())
                        + (", dataPath=" + dataPath + ", socketName=" + socketName)
                        + (", hubId=" + hubId + ", endpointId=" + endpointId)
                        + (", maximumPacketSize=" + maximumPacketSize));

        return marshalFd(
                mService.getNative()
                        .createSocketChannel(
                                type,
                                serviceName,
                                Util.uuidToByteArray(uuid),
                                port,
                                flag & ~PRIVATE_FLAGS,
                                Binder.getCallingUid(),
                                dataPath,
                                socketName,
                                hubId,
                                endpointId,
                                maximumPacketSize));
    }

    @Override
    public void requestMaximumTxDataLength(
            @NonNull BluetoothDevice device, @NonNull AttributionSource source) {
        enforceActiveUser();

        if (!PermissionUtil.enforceConnectForPreflight(mService, source)) {
            return;
        }

        mService.getNative().requestMaximumTxDataLength(device);
    }

    private static boolean invalidPort(int type, int port, boolean listen) {
        if (port == AACP_TAP) {
            return true;
        }
        if (type != BluetoothSocket.TYPE_L2CAP && type != BluetoothSocket.TYPE_LE) {
            return false;
        }
        // Keep the server allocation sentinels. Never let an int alias a PSM by truncation.
        return port > 0xffff
                || (listen ? port < BluetoothAdapter.SOCKET_CHANNEL_AUTO_STATIC_NO_SDP : port <= 0);
    }

    private ParcelFileDescriptor connectTap(BluetoothDevice device, ParcelUuid uuid, int flags) {
        if ((flags & SECURE) != SECURE || !callerIsBtHelper()) {
            return null;
        }
        String address = device.getAddress();
        if (!BluetoothAdapter.checkBluetoothAddress(address)
                || !address.equals(mService.getBrEdrAddress(device))
                || mService.getBondState(device) != BluetoothDevice.BOND_BONDED
                || (mService.getConnectionState(device)
                                & BluetoothDevice.CONNECTION_STATE_ENCRYPTED_BREDR)
                        == 0) {
            return null;
        }
        return marshalFd(
                mService.getNative()
                        .connectSocket(
                                Util.getBytesFromAddress(address),
                                BluetoothSocket.TYPE_L2CAP,
                                Util.uuidToByteArray(uuid),
                                AACP_PSM,
                                SECURE | L2CAP_TAP,
                                Binder.getCallingUid(),
                                BluetoothSocketSettings.DATA_PATH_NO_OFFLOAD,
                                "",
                                0,
                                0,
                                0));
    }

    private int clientSocketFlags(
            int type, ParcelUuid uuid, int port, int flags, int dataPath) {
        flags &= ~PRIVATE_FLAGS;
        if (dataPath != BluetoothSocketSettings.DATA_PATH_NO_OFFLOAD) {
            return flags;
        }
        if (type == BluetoothSocket.TYPE_RFCOMM
                && port == RFCOMM_SDP_PORT
                && (flags & NO_SDP) == 0
                && (CONTROL_UUID.equals(uuid) || LEGACY_UUID.equals(uuid) || SERIAL_UUID.equals(uuid))
                && callerIsBtHelper()) {
            return flags | RFCOMM_PREEMPTIBLE;
        }
        if (type == BluetoothSocket.TYPE_L2CAP && port == AACP_PSM && callerIsBtHelper()) {
            return flags | L2CAP_PREEMPTIBLE;
        }
        return flags;
    }

    private boolean callerIsBtHelper() {
        if (!PermissionUtil.callerHasPrivileged(mService)) {
            return false;
        }
        int uid = Binder.getCallingUid();
        PackageManager pm =
                mService.createContextAsUser(UserHandle.getUserHandleForUid(uid), 0)
                        .getPackageManager();
        String[] packages = pm.getPackagesForUid(uid);
        if (packages == null || packages.length != 1 || !BT_HELPER_PACKAGE.equals(packages[0])) {
            return false;
        }
        try {
            ApplicationInfo app = pm.getApplicationInfo(BT_HELPER_PACKAGE, 0);
            return app.uid == uid
                    && (app.flags & ApplicationInfo.FLAG_SYSTEM) != 0
                    && pm.checkSignatures("android", BT_HELPER_PACKAGE)
                            == PackageManager.SIGNATURE_MATCH;
        } catch (PackageManager.NameNotFoundException e) {
            // The package may have disappeared since the UID lookup.
            return false;
        }
    }

    private void enforceActiveUser() {
        if (!PermissionUtil.callerIsSystemOrActiveOrManagedUser(mService, TAG)) {
            throw new SecurityException("Not allowed for non-active user");
        }
    }

    private void enforceSocketOffloadSupport(int type) {
        if (!(type == BluetoothSocket.TYPE_LE && mService.isLeCocSocketOffloadSupported())
                && !(type == BluetoothSocket.TYPE_RFCOMM
                        && mService.isRfcommSocketOffloadSupported())) {
            throw new IllegalStateException("Unsupported socket type for offload " + type);
        }
    }

    private static ParcelFileDescriptor marshalFd(int fd) {
        if (fd == INVALID_FD) {
            return null;
        }
        return ParcelFileDescriptor.adoptFd(fd);
    }

    private static void logRfcommConnectStartEvent(BluetoothDevice device) {
        MetricsLogger.getInstance()
                .logBluetoothEvent(
                        device,
                        BluetoothStatsLog
                                .BLUETOOTH_CROSS_LAYER_EVENT_REPORTED__EVENT_TYPE__RFCOMM_SOCKET_JAVA_CONNECTION,
                        BluetoothStatsLog.BLUETOOTH_CROSS_LAYER_EVENT_REPORTED__STATE__START,
                        Binder.getCallingUid());
    }
}
