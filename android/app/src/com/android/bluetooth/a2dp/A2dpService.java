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

package com.android.bluetooth.a2dp;

import static android.Manifest.permission.BLUETOOTH_CONNECT;
import static android.bluetooth.BluetoothProfile.CONNECTION_POLICY_ALLOWED;
import static android.bluetooth.BluetoothProfile.CONNECTION_POLICY_FORBIDDEN;
import static android.bluetooth.BluetoothProfile.CONNECTION_POLICY_UNKNOWN;
import static android.bluetooth.BluetoothProfile.STATE_CONNECTED;
import static android.bluetooth.BluetoothProfile.STATE_CONNECTING;
import static android.bluetooth.BluetoothProfile.STATE_DISCONNECTED;
import static android.bluetooth.BluetoothProfile.STATE_DISCONNECTING;

import static java.util.Objects.requireNonNull;
import static java.util.Objects.requireNonNullElseGet;

import android.annotation.NonNull;
import android.app.ActivityManager;
import android.bluetooth.BluetoothA2dp;
import android.bluetooth.BluetoothA2dp.OptionalCodecsPreferenceStatus;
import android.bluetooth.BluetoothA2dp.OptionalCodecsSupportStatus;
import android.bluetooth.BluetoothAdapter;
import android.bluetooth.BluetoothCodecConfig;
import android.bluetooth.BluetoothCodecStatus;
import android.bluetooth.BluetoothCodecType;
import android.bluetooth.BluetoothDevice;
import android.bluetooth.BluetoothProfile;
import android.bluetooth.BluetoothUuid;
import android.bluetooth.BufferConstraints;
import android.companion.CompanionDeviceManager;
import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.media.AudioDeviceCallback;
import android.media.AudioDeviceInfo;
import android.media.AudioManager;
import android.media.BluetoothProfileConnectionInfo;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.os.SystemProperties;
import android.sysprop.BluetoothProperties;
import android.util.Log;

import com.android.bluetooth.BluetoothStatsLog;
import com.android.bluetooth.Util;
import com.android.bluetooth.btservice.ActiveDeviceManager;
import com.android.bluetooth.btservice.AdapterService;
import com.android.bluetooth.btservice.InteropUtil;
import com.android.bluetooth.flags.Flags;
import com.android.bluetooth.profile.ConnectableProfile;
import com.android.bluetooth.profile.ProfileService;
import com.android.bluetooth.storage.BluetoothStorageManager;
import com.android.internal.annotations.GuardedBy;
import com.android.internal.annotations.VisibleForTesting;

import java.util.ArrayList;
import java.util.List;
import java.util.Objects;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.ConcurrentMap;
import java.util.concurrent.Executor;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.RejectedExecutionException;

/** Provides Bluetooth A2DP profile, as a service in the Bluetooth application. */
public class A2dpService extends ConnectableProfile {
    private static final String TAG = A2dpService.class.getSimpleName();

    // TODO(b/240635097): remove in U
    private static final int SOURCE_CODEC_TYPE_OPUS = 6;

    // SSC codecSpecific1 values: UHQ requested/active and UHQ not requested/not active
    private static final long SSC_UHQ_ON = 2001;
    private static final long SSC_UHQ_OFF = 2000;
    // Per-device SSC UHQ choice, stored in device-protected storage (key: device address)
    private static final String SSC_UHQ_PREFERENCE_FILE = "a2dp_ssc_uhq";
    // Automatic UHQ requests per device between resets, so a request that is dropped is retried
    // on the next codec status but never loops
    @VisibleForTesting static final int SSC_UHQ_MAX_ATTEMPTS = 3;

    private final A2dpNativeInterface mNativeInterface;
    private final A2dpCodecConfig mA2dpCodecConfig;
    private final AudioManager mAudioManager;
    private final ActiveDeviceManager mActiveDeviceManager;
    private final CompanionDeviceManager mCompanionDeviceManager;
    private final Looper mLooper;
    private final Handler mHandler;
    // Upper limit of all A2DP devices that are Connected or Connecting
    private final int mMaxConnectedAudioDevices;

    @GuardedBy("mStateMachines")
    private BluetoothDevice mActiveDevice;

    private BluetoothDevice mExposedActiveDevice;
    private final ConcurrentMap<BluetoothDevice, A2dpStateMachine> mStateMachines =
            new ConcurrentHashMap<>();

    // A new link or a new user choice gets a new object. Work finishing on the old one
    // cannot consume attempts or replace a deferred request on the new one.
    private static final class CodecReplay {
        volatile BluetoothCodecConfig manual;
        // Only the serial executor touches these fields.
        int attempts;
        boolean deferredUhq;
        boolean deferredCodec;
    }

    private final ConcurrentMap<BluetoothDevice, CodecReplay> mCodecReplays =
            new ConcurrentHashMap<>();
    private final ExecutorService mCodecExecutorService =
            Executors.newSingleThreadExecutor(r -> new Thread(r, TAG + "-CodecReplay"));
    private volatile Executor mCodecExecutor = mCodecExecutorService;

    // Protect setActiveDevice()/removeActiveDevice() so all invoked is handled sequentially
    private final Object mActiveSwitchingGuard = new Object();

    // Upper limit of all A2DP devices: Bonded or Connected
    private static final int MAX_A2DP_STATE_MACHINES = 50;
    // A2DP Offload Enabled in platform
    private final boolean mA2dpOffloadEnabled;
    private final boolean mUseForegroundPriority;

    private final AudioManagerAudioDeviceCallback mAudioManagerAudioDeviceCallback =
            new AudioManagerAudioDeviceCallback();
    private final AudioDeviceCallback mCodecPreferenceAudioDeviceCallback =
            new CodecPreferenceAudioDeviceCallback();

    public A2dpService(
            AdapterService adapterService,
            BluetoothStorageManager storage,
            ActiveDeviceManager activeDeviceManager,
            CompanionDeviceManager companionDeviceManager) {
        this(
                adapterService,
                storage,
                null,
                activeDeviceManager,
                companionDeviceManager,
                Looper.getMainLooper());
    }

    @VisibleForTesting
    A2dpService(
            AdapterService adapterService,
            BluetoothStorageManager storage,
            A2dpNativeInterface nativeInterface,
            ActiveDeviceManager activeDeviceManager,
            CompanionDeviceManager companionDeviceManager,
            Looper looper) {
        super(BluetoothProfile.A2DP, adapterService, storage);
        mNativeInterface =
                requireNonNullElseGet(
                        nativeInterface,
                        () ->
                                new A2dpNativeInterface(
                                        getAdapterService(),
                                        new A2dpNativeCallback(getAdapterService(), this)));
        mAudioManager = requireNonNull(obtainSystemService(AudioManager.class));
        mActiveDeviceManager = activeDeviceManager;
        mCompanionDeviceManager = companionDeviceManager;

        ActivityManager am = getSystemService(ActivityManager.class);
        boolean isLowRam = am != null && am.isLowRamDevice();
        boolean isBatteryless = SystemProperties.getBoolean("ro.config.batteryless", false);

        mUseForegroundPriority = isBatteryless && isLowRam;
        Log.i(TAG, "Using foreground priority intent broadcasts: " + mUseForegroundPriority);

        mLooper = requireNonNull(looper);
        mHandler = new Handler(mLooper);

        mMaxConnectedAudioDevices = getAdapterService().getMaxConnectedAudioDevices();
        Log.i(TAG, "Max connected audio devices set to " + mMaxConnectedAudioDevices);

        mA2dpCodecConfig = new A2dpCodecConfig(this, mNativeInterface, mAudioManager);

        mNativeInterface.init(
                mMaxConnectedAudioDevices,
                mA2dpCodecConfig.codecConfigPriorities(),
                mA2dpCodecConfig.codecConfigOffloading(),
                getStorage().getA2dpDevicesWithOptionalCodecsDisabled());

        mA2dpOffloadEnabled = getAdapterService().isA2dpOffloadEnabled();
        Log.d(TAG, "A2DP offload flag set to " + mA2dpOffloadEnabled);

        if (!Flags.admCentralizeActiveDeviceHandling()) {
            mAudioManager.registerAudioDeviceCallback(mAudioManagerAudioDeviceCallback, mHandler);
        }
        mAudioManager.registerAudioDeviceCallback(mCodecPreferenceAudioDeviceCallback, mHandler);
    }

    public static boolean isEnabled() {
        return BluetoothProperties.isProfileA2dpSourceEnabled().orElse(false);
    }

    @Override
    protected IProfileServiceBinder initBinder() {
        return new A2dpServiceBinder(this);
    }

    @Override
    public void cleanup() {
        Log.i(TAG, "cleanup()");

        // Step 9: Clear active device and stop playing audio
        removeActiveDevice(true);

        // Step 7: Unregister Audio Device Callback
        if (!Flags.admCentralizeActiveDeviceHandling()) {
            mAudioManager.unregisterAudioDeviceCallback(mAudioManagerAudioDeviceCallback);
        }
        mAudioManager.unregisterAudioDeviceCallback(mCodecPreferenceAudioDeviceCallback);
        stopSscUhqRequests();

        // Step 6: Cleanup native interface
        mNativeInterface.cleanup();

        // Step 4: Destroy state machines and stop handler thread
        synchronized (mStateMachines) {
            for (A2dpStateMachine sm : mStateMachines.values()) {
                sm.doQuit();
            }
            mStateMachines.clear();
        }

        mHandler.removeCallbacksAndMessages(null);
    }

    CompanionDeviceManager getCompanionDeviceManager() {
        return mCompanionDeviceManager;
    }

    @Override
    public boolean connect(BluetoothDevice device) {
        Log.d(TAG, "connect(): " + device);

        if (!okToConnect(device)) {
            return false;
        }

        if (!Util.arrayContains(
                getAdapterService().getRemoteUuids(device), BluetoothUuid.A2DP_SINK)) {
            Log.e(TAG, "Cannot connect to " + device + " : Remote does not have A2DP Sink UUID");
            return false;
        }

        synchronized (mStateMachines) {
            if (!connectionAllowedCheckMaxDevices(device)) {
                // when mMaxConnectedAudioDevices is one, disconnect current device first.
                if (mMaxConnectedAudioDevices == 1) {
                    List<BluetoothDevice> sinks =
                            getDevicesMatchingConnectionStates(
                                    new int[] {
                                        STATE_CONNECTED, STATE_CONNECTING, STATE_DISCONNECTING
                                    });
                    for (BluetoothDevice sink : sinks) {
                        if (sink.equals(device)) {
                            Log.w(TAG, "Connecting to device " + device + " : disconnect skipped");
                            continue;
                        }
                        disconnect(sink);
                    }
                } else {
                    Log.e(TAG, "Cannot connect to " + device + " : too many connected devices");
                    return false;
                }
            }
            A2dpStateMachine smConnect = getOrCreateStateMachine(device);
            if (smConnect == null) {
                Log.e(TAG, "Cannot connect to " + device + " : no state machine");
                return false;
            }
            smConnect.sendMessage(A2dpStateMachine.MESSAGE_CONNECT);
            return true;
        }
    }

    /**
     * Disconnects A2dp for the remote bluetooth device
     *
     * @param device is the device with which we would like to disconnect a2dp
     * @return true if profile disconnected, false if device not connected over a2dp
     */
    @Override
    public boolean disconnect(BluetoothDevice device) {
        Log.d(TAG, "disconnect(): " + device);

        synchronized (mStateMachines) {
            A2dpStateMachine sm = mStateMachines.get(device);
            if (sm == null) {
                Log.e(TAG, "Ignored disconnect request for " + device + " : no state machine");
                return false;
            }
            sm.sendMessage(A2dpStateMachine.MESSAGE_DISCONNECT);
            return true;
        }
    }

    public List<BluetoothDevice> getConnectedDevices() {
        synchronized (mStateMachines) {
            List<BluetoothDevice> devices = new ArrayList<>();
            for (A2dpStateMachine sm : mStateMachines.values()) {
                if (sm.isConnected()) {
                    devices.add(sm.getDevice());
                }
            }
            return devices;
        }
    }

    /**
     * Check whether can connect to a peer device. The check considers the maximum number of
     * connected peers.
     *
     * @param device the peer device to connect to
     * @return true if connection is allowed, otherwise false
     */
    private boolean connectionAllowedCheckMaxDevices(BluetoothDevice device) {
        int connected = 0;
        // Count devices that are in the process of connecting or already connected
        synchronized (mStateMachines) {
            for (A2dpStateMachine sm : mStateMachines.values()) {
                switch (sm.getConnectionState()) {
                    case STATE_CONNECTING, STATE_CONNECTED -> {
                        if (Objects.equals(device, sm.getDevice())) {
                            return true; // Already connected or accounted for
                        }
                        connected++;
                    }
                    default -> {} // Nothing to do
                }
            }
        }
        return (connected < mMaxConnectedAudioDevices);
    }

    /**
     * Check whether can connect to a peer device. The check considers a number of factors during
     * the evaluation.
     *
     * @param device the peer device to connect to
     * @param isOutgoingRequest if true, the check is for outgoing connection request, otherwise is
     *     for incoming connection request
     * @return true if connection is allowed, otherwise false
     */
    public boolean okToConnect(BluetoothDevice device, boolean isOutgoingRequest) {
        Log.i(TAG, "okToConnect: device " + device + " isOutgoingRequest: " + isOutgoingRequest);
        // Check if this is an incoming connection in Quiet mode.
        if (!Flags.limitQuietModeToAutoconnect()
                && getAdapterService().isQuietModeEnabled()
                && !isOutgoingRequest) {
            Log.e(TAG, "okToConnect: cannot connect to " + device + " : quiet mode enabled");
            return false;
        }
        // Check if too many devices
        if (!connectionAllowedCheckMaxDevices(device)) {
            Log.e(
                    TAG,
                    "okToConnect: cannot connect to " + device + " : too many connected devices");
            return false;
        }
        // Check connectionPolicy and accept or reject the connection.
        int connectionPolicy = getConnectionPolicy(device);
        if (connectionPolicy != CONNECTION_POLICY_UNKNOWN
                && connectionPolicy != CONNECTION_POLICY_ALLOWED) {
            var feature = InteropUtil.InteropFeature.INTEROP_DISABLE_PROFILE_FALLBACK;
            var matched = getAdapterService().interopMatchDevice(feature, device);
            Log.d(TAG, "INTEROP_DISABLE_PROFILE_FALLBACK: matched=" + matched);
            if (!isOutgoingRequest && !matched) {
                final var headset = getAdapterService().getProfileManager().getHeadset();
                if (headset.isPresent() && headset.get().okToAcceptConnection(device, true)) {
                    Log.d(
                            TAG,
                            "okToConnect: return false, Fallback connection to allowed HFP"
                                    + " profile");
                    headset.get().connect(device);
                    return false;
                }
            }
            // Otherwise, reject the connection if connectionPolicy is not valid.
            Log.w(TAG, "okToConnect: return false, connectionPolicy=" + connectionPolicy);
            return false;
        }
        return true;
    }

    List<BluetoothDevice> getDevicesMatchingConnectionStates(int[] states) {
        List<BluetoothDevice> devices = new ArrayList<>();
        if (states == null) {
            return devices;
        }
        final var bondedDevices = getAdapterService().getBondedDevices();
        synchronized (mStateMachines) {
            for (BluetoothDevice device : bondedDevices) {
                if (!Util.arrayContains(
                        getAdapterService().getRemoteUuids(device), BluetoothUuid.A2DP_SINK)) {
                    continue;
                }
                int connectionState = STATE_DISCONNECTED;
                A2dpStateMachine sm = mStateMachines.get(device);
                if (sm != null) {
                    connectionState = sm.getConnectionState();
                }
                for (int state : states) {
                    if (connectionState == state) {
                        devices.add(device);
                        break;
                    }
                }
            }
            return devices;
        }
    }

    /**
     * Get the list of devices that have state machines.
     *
     * @return the list of devices that have state machines
     */
    @VisibleForTesting
    List<BluetoothDevice> getDevices() {
        List<BluetoothDevice> devices = new ArrayList<>();
        synchronized (mStateMachines) {
            for (A2dpStateMachine sm : mStateMachines.values()) {
                devices.add(sm.getDevice());
            }
            return devices;
        }
    }

    @Override
    public int getConnectionState(BluetoothDevice device) {
        synchronized (mStateMachines) {
            A2dpStateMachine sm = mStateMachines.get(device);
            if (sm == null) {
                return STATE_DISCONNECTED;
            }
            return sm.getConnectionState();
        }
    }

    /**
     * Removes the current active device.
     *
     * @param stopAudio whether the current media playback should be stopped.
     * @return true on success, otherwise false
     */
    public boolean removeActiveDevice(boolean stopAudio) {
        synchronized (mActiveSwitchingGuard) {
            BluetoothDevice previousActiveDevice = null;
            synchronized (mStateMachines) {
                if (mActiveDevice == null) return true;
                previousActiveDevice = mActiveDevice;
                mActiveDevice = null;
            }

            // Make sure the volume is stored before the device is removed from active status.
            getAdapterService()
                    .getProfileManager()
                    .getAvrcpTarget()
                    .ifPresent(avrcpTarget -> avrcpTarget.handleA2dpActiveDeviceChanged(null));

            updateAndBroadcastActiveDevice(null);

            // Make sure the Audio Manager knows the previous active device is no longer active.
            mAudioManager.handleBluetoothActiveDeviceChanged(
                    null,
                    previousActiveDevice,
                    BluetoothProfileConnectionInfo.createA2dpInfo(!stopAudio, -1));

            synchronized (mStateMachines) {
                // Make sure the Active device in native layer is set to null and audio is off
                if (!mNativeInterface.setActiveDevice(null)) {
                    Log.w(
                            TAG,
                            "setActiveDevice(null): Cannot remove active device in native "
                                    + "layer");
                    return false;
                }
            }
        }
        return true;
    }

    /**
     * Process a change in the silence mode for a {@link BluetoothDevice}.
     *
     * @param device the device to change silence mode
     * @param silence true to enable silence mode, false to disable.
     * @return true on success, false on error
     */
    public boolean setSilenceMode(@NonNull BluetoothDevice device, boolean silence) {
        Log.d(TAG, "setSilenceMode(" + device + "): " + silence);
        synchronized (mStateMachines) {
            if (silence && Objects.equals(mActiveDevice, device)) {
                removeActiveDevice(true);
            } else if (!silence && mActiveDevice == null) {
                // Set the device as the active device if currently no active device.
                setActiveDevice(device);
            }
        }
        if (!mNativeInterface.setSilenceDevice(device, silence)) {
            Log.e(TAG, "Cannot set " + device + " silence mode " + silence + " in native layer");
            return false;
        }
        return true;
    }

    /**
     * Set the active device.
     *
     * @param device the active device. Should not be null.
     * @return true on success, otherwise false
     */
    public boolean setActiveDevice(@NonNull BluetoothDevice device) {
        if (device == null) {
            Log.e(TAG, "device should not be null!");
            return false;
        }

        synchronized (mActiveSwitchingGuard) {
            A2dpStateMachine sm = null;
            BluetoothDevice previousActiveDevice = null;
            synchronized (mStateMachines) {
                if (Objects.equals(device, mActiveDevice)) {
                    Log.i(
                            TAG,
                            "setActiveDevice("
                                    + device
                                    + "): current is "
                                    + mActiveDevice
                                    + " no changed");
                    // returns true since the device is activated even double attempted
                    return true;
                }
                Log.d(TAG, "setActiveDevice(" + device + "): current is " + mActiveDevice);
                sm = mStateMachines.get(device);
                if (sm == null) {
                    Log.e(
                            TAG,
                            "setActiveDevice("
                                    + device
                                    + "): Cannot set as active: "
                                    + "no state machine");
                    return false;
                }
                if (sm.getConnectionState() != STATE_CONNECTED) {
                    Log.e(
                            TAG,
                            "setActiveDevice("
                                    + device
                                    + "): Cannot set as active: "
                                    + "device is not connected");
                    return false;
                }
                previousActiveDevice = mActiveDevice;
                mActiveDevice = device;
            }

            // Switch from one A2DP to another A2DP device
            Log.d(TAG, "Switch A2DP devices to " + device + " from " + previousActiveDevice);

            updateLowLatencyAudioSupport(device);

            BluetoothDevice newActiveDevice = null;
            synchronized (mStateMachines) {
                if (!mNativeInterface.setActiveDevice(device)) {
                    Log.e(
                            TAG,
                            "setActiveDevice("
                                    + device
                                    + "): Cannot set as active in native "
                                    + "layer");
                    if (Flags.a2dpActiveDeviceRollbackOnSwitchFailure()) {
                        // Revert mActiveDevice to the previous active device if the native layer
                        // fails to set the active device.
                        mActiveDevice = previousActiveDevice;
                        A2dpStateMachine prevSm =
                                previousActiveDevice != null
                                        ? mStateMachines.get(previousActiveDevice)
                                        : null;
                        if (prevSm != null && prevSm.getConnectionState() == STATE_CONNECTED) {
                            updateLowLatencyAudioSupport(previousActiveDevice);
                        } else if (previousActiveDevice != null) {
                            // If previous device has already disconnected, cleanly clear active
                            // status.
                            Log.e(
                                    TAG,
                                    "setActiveDevice("
                                            + device
                                            + "): failed to revert to previous active device, "
                                            + "previous device disconnected");
                            removeActiveDevice(true);
                        }
                    } else {
                        // Remove active device and stop playing audio.
                        removeActiveDevice(true);
                    }
                    return false;
                }
                // Send an intent with the active device codec config
                BluetoothCodecStatus codecStatus = sm.getCodecStatus();
                if (codecStatus != null) {
                    broadcastCodecConfig(mActiveDevice, codecStatus);
                }
                newActiveDevice = mActiveDevice;
            }

            // Tasks of Bluetooth are done, and now restore the AudioManager side.
            int rememberedVolume = -1;
            final var avrcpTarget = getAdapterService().getProfileManager().getAvrcpTarget();
            if (avrcpTarget.isPresent()) {
                rememberedVolume = avrcpTarget.get().getRememberedVolumeForDevice(newActiveDevice);
                // Make sure the volume is stored before the device is set to active.
                avrcpTarget.get().handleA2dpActiveDeviceChanged(newActiveDevice);
            }
            // Make sure the Audio Manager knows the previous Active device is disconnected,
            // and the new Active device is connected.
            // And inform the Audio Service about the codec configuration
            // change, so the Audio Service can reset accordingly the audio
            // feeding parameters in the Audio HAL to the Bluetooth stack.
            mAudioManager.handleBluetoothActiveDeviceChanged(
                    newActiveDevice,
                    previousActiveDevice,
                    BluetoothProfileConnectionInfo.createA2dpInfo(true, rememberedVolume));
        }
        return true;
    }

    /**
     * Get the active device.
     *
     * @return the active device or null if no device is active
     */
    public BluetoothDevice getActiveDevice() {
        synchronized (mStateMachines) {
            return mActiveDevice;
        }
    }

    public boolean useForegroundPriority() {
        return mUseForegroundPriority;
    }

    private boolean isActiveDevice(BluetoothDevice device) {
        synchronized (mStateMachines) {
            return (device != null) && Objects.equals(device, mActiveDevice);
        }
    }

    /**
     * Set connection policy of the profile and connects it if connectionPolicy is {@link
     * BluetoothProfile#CONNECTION_POLICY_ALLOWED} or disconnects if connectionPolicy is {@link
     * BluetoothProfile#CONNECTION_POLICY_FORBIDDEN}
     *
     * <p>The device should already be paired. Connection policy can be one of: {@link
     * BluetoothProfile#CONNECTION_POLICY_ALLOWED}, {@link
     * BluetoothProfile#CONNECTION_POLICY_FORBIDDEN}, {@link
     * BluetoothProfile#CONNECTION_POLICY_UNKNOWN}
     *
     * @param device Paired bluetooth device
     * @param connectionPolicy is the connection policy to set to for this profile
     * @return true if connectionPolicy is set, false on error
     */
    @Override
    public boolean setConnectionPolicy(BluetoothDevice device, int connectionPolicy) {
        Log.d(TAG, "Saved connectionPolicy " + device + " = " + connectionPolicy);

        getAdapterService().setProfileConnectionPolicy(device, getProfileId(), connectionPolicy);
        if (Flags.a2dpForwardConnectionPolicyToBtif()) {
            mNativeInterface.setConnectionPolicy(device, connectionPolicy);
        }

        if (connectionPolicy == CONNECTION_POLICY_ALLOWED) {
            connect(device);
        } else if (connectionPolicy == CONNECTION_POLICY_FORBIDDEN) {
            disconnect(device);
        }
        return true;
    }

    public void setAvrcpAbsoluteVolume(int volume) {
        getAdapterService()
                .getProfileManager()
                .getAvrcpTarget()
                .ifPresent(avrcpTarget -> avrcpTarget.sendVolumeChanged(volume));
    }

    boolean isA2dpPlaying(BluetoothDevice device) {
        Log.d(TAG, "isA2dpPlaying(" + device + ")");
        synchronized (mStateMachines) {
            A2dpStateMachine sm = mStateMachines.get(device);
            if (sm == null) {
                return false;
            }
            return sm.isPlaying();
        }
    }

    /** Returns the list of locally supported codec types. */
    public List<BluetoothCodecType> getSupportedCodecTypes() {
        Log.d(TAG, "getSupportedCodecTypes()");
        return mNativeInterface.getSupportedCodecTypes();
    }

    /**
     * Gets the current codec status (configuration and capability).
     *
     * @param device the remote Bluetooth device. If null, use the current active A2DP Bluetooth
     *     device.
     * @return the current codec status
     */
    public BluetoothCodecStatus getCodecStatus(BluetoothDevice device) {
        Log.d(TAG, "getCodecStatus(" + device + ")");
        synchronized (mStateMachines) {
            if (device == null) {
                device = mActiveDevice;
            }
            if (device == null) {
                return null;
            }
            A2dpStateMachine sm = mStateMachines.get(device);
            if (sm != null) {
                return sm.getCodecStatus();
            }
            return null;
        }
    }

    /**
     * Sets the codec configuration preference.
     *
     * @param device the remote Bluetooth device. If null, use the current active A2DP Bluetooth
     *     device.
     * @param codecConfig the codec configuration preference
     */
    public void setCodecConfigPreference(BluetoothDevice device, BluetoothCodecConfig codecConfig) {
        Log.d(TAG, "setCodecConfigPreference(" + device + "): " + Objects.toString(codecConfig));
        if (device == null) {
            synchronized (mStateMachines) {
                device = mActiveDevice;
            }
        }
        if (device == null) {
            Log.e(TAG, "setCodecConfigPreference: Invalid device");
            return;
        }
        if (codecConfig == null) {
            Log.e(TAG, "setCodecConfigPreference: Codec config can't be null");
            return;
        }
        CodecReplay previous = mCodecReplays.get(device);
        BluetoothCodecStatus status = getCodecStatus(device);
        if (status == null) {
            Log.e(TAG, "setCodecConfigPreference: Codec status is null");
            return;
        }
        if (previous == null || !isCurrent(device, previous)) {
            return;
        }
        if (!status.isCodecConfigSelectable(codecConfig)
                || status.getCodecsSelectableCapabilities().stream()
                        .noneMatch(BluetoothCodecConfig::isMandatoryCodec)) {
            return;
        }
        CodecReplay replay = new CodecReplay();
        replay.manual = codecConfig;
        synchronized (mCodecReplays) {
            if (!mCodecReplays.replace(device, previous, replay)) {
                return;
            }
            BluetoothCodecType codecType = codecConfig.getExtendedCodecType();
            if (codecType != null
                    && codecConfig.getCodecPriority()
                            == BluetoothCodecConfig.CODEC_PRIORITY_HIGHEST) {
                getStorage().setA2dpCodecIdPreference(device, codecType.getCodecId());
            }
            updateSscUhqPreference(device, codecConfig);
        }
        BluetoothDevice target = device;
        executeCodecReplay(() -> applyManualRequest(target, replay));
    }

    @VisibleForTesting
    void stopSscUhqRequests() {
        mCodecExecutorService.shutdownNow();
        mCodecReplays.clear();
    }

    @VisibleForTesting
    void setSscUhqExecutor(Executor executor) {
        mCodecExecutor = requireNonNull(executor);
    }

    @VisibleForTesting
    int getDeferredCodecReplayCount(BluetoothDevice device) {
        CodecReplay replay = mCodecReplays.get(device);
        return replay == null ? 0 : (replay.deferredUhq ? 1 : 0) + (replay.deferredCodec ? 1 : 0);
    }

    private static boolean isSscCodec(BluetoothCodecConfig codecConfig) {
        BluetoothCodecType codecType =
                codecConfig == null ? null : codecConfig.getExtendedCodecType();
        return codecType != null && codecType.getCodecId() == BluetoothCodecType.CODEC_ID_SSC;
    }

    private SharedPreferences getSscUhqPreferences() {
        return getAdapterService()
                .createDeviceProtectedStorageContext()
                .getSharedPreferences(SSC_UHQ_PREFERENCE_FILE, Context.MODE_PRIVATE);
    }

    @VisibleForTesting
    boolean getSscUhqPreference(BluetoothDevice device) {
        return getSscUhqPreferences().getBoolean(device.getAddress(), false);
    }

    /** Returns the stored UHQ choice of a device, or null when the user never made one. */
    private Boolean getStoredSscUhqChoice(BluetoothDevice device) {
        SharedPreferences preferences = getSscUhqPreferences();
        String address = device.getAddress();
        return preferences.contains(address) ? preferences.getBoolean(address, false) : null;
    }

    /** Remembers the UHQ choice of an SSC request: on, off, or unchanged. */
    private void updateSscUhqPreference(BluetoothDevice device, BluetoothCodecConfig codecConfig) {
        if (!isSscCodec(codecConfig)) {
            return;
        }
        long preference = codecConfig.getCodecSpecific1();
        int sampleRate = codecConfig.getSampleRate();
        boolean enabled;
        if (preference == SSC_UHQ_ON || preference == SSC_UHQ_OFF) {
            enabled = preference == SSC_UHQ_ON;
        } else if (sampleRate == BluetoothCodecConfig.SAMPLE_RATE_96000) {
            enabled = true;
        } else if (sampleRate == BluetoothCodecConfig.SAMPLE_RATE_44100
                || sampleRate == BluetoothCodecConfig.SAMPLE_RATE_48000) {
            enabled = false;
        } else {
            return;
        }
        getSscUhqPreferences().edit().putBoolean(device.getAddress(), enabled).apply();
    }

    private void executeCodecReplay(Runnable task) {
        try {
            mCodecExecutor.execute(task);
        } catch (RejectedExecutionException e) {
            Log.w(TAG, "Codec replay dropped");
        }
    }

    private boolean isCurrent(BluetoothDevice device, CodecReplay replay) {
        return !mCodecExecutorService.isShutdown()
                && !Thread.currentThread().isInterrupted()
                && getConnectionState(device) == STATE_CONNECTED
                && getAdapterService().getBondState(device) == BluetoothDevice.BOND_BONDED
                && mCodecReplays.get(device) == replay;
    }

    private void applyManualRequest(BluetoothDevice device, CodecReplay replay) {
        BluetoothCodecConfig request = replay.manual;
        if (request == null || !isCurrent(device, replay) || !hasA2dpOutput(device)) {
            return;
        }
        BluetoothCodecStatus status = getCodecStatus(device);
        if (status == null || !isCurrent(device, replay)) {
            return;
        }
        // The previous native request can still be awaiting its status notification.
        boolean sent = mA2dpCodecConfig.setCodecConfigPreference(device, status, request, true);
        if (sent && !isSscCodec(request)) {
            replay.attempts = SSC_UHQ_MAX_ATTEMPTS;
        }
        replay.manual = null;
    }

    // The state machine retains the previous status across disconnects. Only a new report
    // establishes a replay target for this link.
    boolean sscCodecStatusUpdated(BluetoothDevice device, BluetoothCodecStatus status) {
        int state = getConnectionState(device);
        if (mCodecExecutorService.isShutdown()
                || (state != STATE_CONNECTING && state != STATE_CONNECTED)) {
            return false;
        }
        CodecReplay first = new CodecReplay();
        CodecReplay replay = mCodecReplays.computeIfAbsent(device, d -> first);
        if (!isSscCodec(status.getCodecConfig())) {
            executeCodecReplay(
                    () -> {
                        replay.attempts = 0;
                        replay.deferredUhq = false;
                    });
        } else if (state == STATE_CONNECTED) {
            queueSscUhq(device, replay, status);
        }
        return replay == first;
    }

    private void queueSscUhq(
            BluetoothDevice device, CodecReplay replay, BluetoothCodecStatus status) {
        if (createSscUhqRequest(status, getStoredSscUhqChoice(device)) != null
                && getOptionalCodecsEnabled(device)
                        != BluetoothA2dp.OPTIONAL_CODECS_PREF_DISABLED) {
            executeCodecReplay(() -> requestSscUhq(device, replay));
        }
    }

    private void requestSscUhq(BluetoothDevice device, CodecReplay replay) {
        replay.deferredUhq = false;
        if (!isCurrent(device, replay)
                || replay.manual != null
                || replay.attempts >= SSC_UHQ_MAX_ATTEMPTS) {
            return;
        }
        long codecId = getStorage().getA2dpCodecIdPreference(device);
        if (codecId != BluetoothStorageManager.CODEC_ID_PREFERENCE_NONE
                && codecId != BluetoothCodecType.CODEC_ID_SSC) {
            return;
        }
        BluetoothCodecStatus status = getCodecStatus(device);
        if (status == null) {
            return;
        }
        BluetoothCodecConfig request = createSscUhqRequest(status, getStoredSscUhqChoice(device));
        if (request == null) {
            return;
        }
        if (!hasA2dpOutput(device)) {
            replay.deferredUhq =
                    getOptionalCodecsEnabled(device) != BluetoothA2dp.OPTIONAL_CODECS_PREF_DISABLED;
            return;
        }
        if (status.equals(getCodecStatus(device))
                && getOptionalCodecsEnabled(device) != BluetoothA2dp.OPTIONAL_CODECS_PREF_DISABLED
                && isCurrent(device, replay)
                && mA2dpCodecConfig.setCodecConfigPreference(device, status, request)) {
            replay.attempts++;
        }
    }

    /**
     * Builds the request that makes the active UHQ state follow the stored choice, for a codec
     * status whose current codec is SSC. Returns null when no request applies.
     *
     * <ul>
     *   <li>Choice on, UHQ not active, an SSC capability with 96 kHz: the UHQ on request.
     *   <li>Choice off, UHQ active: the UHQ off request, sample rate and bits left to the stack.
     *   <li>No stored choice (null): nothing, a UHQ the peer chose stays.
     * </ul>
     */
    @VisibleForTesting
    static BluetoothCodecConfig createSscUhqRequest(
            BluetoothCodecStatus codecStatus, Boolean storedChoice) {
        BluetoothCodecConfig codecConfig = codecStatus.getCodecConfig();
        if (storedChoice == null || !isSscCodec(codecConfig)) {
            return null;
        }
        boolean uhqActive = codecConfig.getCodecSpecific1() == SSC_UHQ_ON;
        if (storedChoice == uhqActive) {
            return null;
        }
        for (BluetoothCodecConfig capability : codecStatus.getCodecsSelectableCapabilities()) {
            if (!isSscCodec(capability)) {
                continue;
            }
            if (!storedChoice) {
                return new BluetoothCodecConfig.Builder()
                        .setExtendedCodecType(capability.getExtendedCodecType())
                        .setCodecPriority(BluetoothCodecConfig.CODEC_PRIORITY_HIGHEST)
                        .setSampleRate(BluetoothCodecConfig.SAMPLE_RATE_NONE)
                        .setBitsPerSample(BluetoothCodecConfig.BITS_PER_SAMPLE_NONE)
                        .setChannelMode(codecConfig.getChannelMode())
                        .setCodecSpecific1(SSC_UHQ_OFF)
                        .build();
            }
            if ((capability.getSampleRate() & BluetoothCodecConfig.SAMPLE_RATE_96000) != 0) {
                return new BluetoothCodecConfig.Builder()
                        .setExtendedCodecType(capability.getExtendedCodecType())
                        .setCodecPriority(BluetoothCodecConfig.CODEC_PRIORITY_HIGHEST)
                        .setSampleRate(BluetoothCodecConfig.SAMPLE_RATE_96000)
                        .setBitsPerSample(BluetoothCodecConfig.BITS_PER_SAMPLE_32)
                        .setChannelMode(codecConfig.getChannelMode())
                        .setCodecSpecific1(SSC_UHQ_ON)
                        .build();
            }
        }
        return null;
    }

    /**
     * Enables the optional codecs.
     *
     * @param device the remote Bluetooth device. If null, use the current active A2DP Bluetooth
     *     device.
     */
    public void enableOptionalCodecs(BluetoothDevice device) {
        Log.d(TAG, "enableOptionalCodecs(" + device + ")");
        if (device == null) {
            synchronized (mStateMachines) {
                device = mActiveDevice;
            }
        }
        if (device == null) {
            Log.e(TAG, "enableOptionalCodecs: Invalid device");
            return;
        }
        if (getSupportsOptionalCodecs(device) != BluetoothA2dp.OPTIONAL_CODECS_SUPPORTED) {
            Log.e(TAG, "enableOptionalCodecs: No optional codecs");
            return;
        }
        BluetoothCodecStatus codecStatus = getCodecStatus(device);
        if (codecStatus == null) {
            Log.e(TAG, "enableOptionalCodecs: Codec status is null");
            return;
        }
        updateLowLatencyAudioSupport(device);
        if (Flags.a2dpStoreOptionalCodecsDisabledDevicesInNative()) {
            mNativeInterface.setOptionalCodecsEnabled(device, true);
        } else {
            mA2dpCodecConfig.enableOptionalCodecs(device, codecStatus);
        }
    }

    /**
     * Disables the optional codecs.
     *
     * @param device the remote Bluetooth device. If null, use the current active A2DP Bluetooth
     *     device.
     */
    public void disableOptionalCodecs(BluetoothDevice device) {
        Log.d(TAG, "disableOptionalCodecs(" + device + ")");
        if (device == null) {
            synchronized (mStateMachines) {
                device = mActiveDevice;
            }
        }
        if (device == null) {
            Log.e(TAG, "disableOptionalCodecs: Invalid device");
            return;
        }
        if (getSupportsOptionalCodecs(device) != BluetoothA2dp.OPTIONAL_CODECS_SUPPORTED) {
            Log.e(TAG, "disableOptionalCodecs: No optional codecs");
            return;
        }
        updateLowLatencyAudioSupport(device);
        if (Flags.a2dpStoreOptionalCodecsDisabledDevicesInNative()) {
            mNativeInterface.setOptionalCodecsEnabled(device, false);
        } else {
            BluetoothCodecStatus codecStatus = getCodecStatus(device);
            if (codecStatus == null) {
                Log.e(TAG, "disableOptionalCodecs: Codec status is null");
                return;
            }
            mA2dpCodecConfig.disableOptionalCodecs(device, codecStatus.getCodecConfig());
        }
    }

    /**
     * Checks whether optional codecs are supported
     *
     * @param device is the remote bluetooth device.
     * @return whether optional codecs are supported. Possible values are: {@link
     *     OptionalCodecsSupportStatus#OPTIONAL_CODECS_SUPPORTED}, {@link
     *     OptionalCodecsSupportStatus#OPTIONAL_CODECS_NOT_SUPPORTED}, {@link
     *     OptionalCodecsSupportStatus#OPTIONAL_CODECS_SUPPORT_UNKNOWN}.
     */
    public @OptionalCodecsSupportStatus int getSupportsOptionalCodecs(BluetoothDevice device) {
        return getStorage().getA2dpOptionalCodecsSupported(device);
    }

    public void setSupportsOptionalCodecs(BluetoothDevice device, boolean doesSupport) {
        int value =
                doesSupport
                        ? BluetoothA2dp.OPTIONAL_CODECS_SUPPORTED
                        : BluetoothA2dp.OPTIONAL_CODECS_NOT_SUPPORTED;
        getStorage().setA2dpOptionalCodecsSupported(device, value);
    }

    /**
     * Checks whether optional codecs are enabled
     *
     * @param device is the remote bluetooth device
     * @return whether the optional codecs are enabled.
     */
    public @OptionalCodecsPreferenceStatus int getOptionalCodecsEnabled(BluetoothDevice device) {
        return getStorage().getA2dpOptionalCodecsEnabled(device);
    }

    /**
     * Save the optional codecs status for device in storage and reconfigure codec config.
     *
     * @param device is the remote bluetooth device
     * @param value is the new status for the optional codecs.
     */
    public void setOptionalCodecsEnabled(
            BluetoothDevice device, @OptionalCodecsPreferenceStatus int value) {
        synchronized (mCodecReplays) {
            // Publish the HD setting before a new replay can see a cleared codec choice.
            getStorage().setA2dpOptionalCodecsEnabled(device, value);
            long codecId = getStorage().getA2dpCodecIdPreference(device);
            boolean mandatory = codecId == BluetoothCodecType.CODEC_ID_SBC;
            boolean disabled = value == BluetoothA2dp.OPTIONAL_CODECS_PREF_DISABLED;
            boolean conflicts =
                    codecId != BluetoothStorageManager.CODEC_ID_PREFERENCE_NONE
                            && ((value == BluetoothA2dp.OPTIONAL_CODECS_PREF_ENABLED && mandatory)
                                    || (disabled && !mandatory));
            if (conflicts) {
                getStorage()
                        .setA2dpCodecIdPreference(
                                device, BluetoothStorageManager.CODEC_ID_PREFERENCE_NONE);
            }
            // A saved UHQ choice can have pending work even without a saved codec ID.
            if (disabled || conflicts) {
                mCodecReplays.replace(device, new CodecReplay());
            }
        }
        if (Flags.a2dpMergeOptionalCodecsEnableDisableApi()) {
            applyOptionalCodecsEnabled(device, value);
        }
    }

    private void applyOptionalCodecsEnabled(
            BluetoothDevice device, @OptionalCodecsPreferenceStatus int value) {
        if (value == BluetoothA2dp.OPTIONAL_CODECS_PREF_DISABLED) {
            disableOptionalCodecs(device);
        } else {
            enableOptionalCodecs(device);
        }
    }

    /**
     * Get dynamic audio buffer size supported type
     *
     * @return support
     *     <p>Possible values are {@link BluetoothA2dp#DYNAMIC_BUFFER_SUPPORT_NONE}, {@link
     *     BluetoothA2dp#DYNAMIC_BUFFER_SUPPORT_A2DP_OFFLOAD}, {@link
     *     BluetoothA2dp#DYNAMIC_BUFFER_SUPPORT_A2DP_SOFTWARE_ENCODING}.
     */
    public int getDynamicBufferSupport() {
        return getAdapterService().getDynamicBufferSupport();
    }

    /**
     * Get dynamic audio buffer size
     *
     * @return BufferConstraints
     */
    public BufferConstraints getBufferConstraints() {
        return getAdapterService().getBufferConstraints();
    }

    /**
     * Set dynamic audio buffer size
     *
     * @param codec Audio codec
     * @param value buffer millis
     * @return true if the settings is successful, false otherwise
     */
    public boolean setBufferLengthMillis(int codec, int value) {
        return getAdapterService().setBufferLengthMillis(codec, value);
    }

    void onConnectionStateChangedFromNative(BluetoothDevice device, int state, int reason) {
        if (!isAvailable()) {
            Log.w(TAG, "onConnectionStateChangedFromNative(): service is not available");
            return;
        }
        synchronized (mStateMachines) {
            A2dpStateMachine sm = mStateMachines.get(device);
            if (sm == null
                    && (state == STATE_CONNECTED || state == STATE_CONNECTING)
                    && connectionAllowedCheckMaxDevices(device)) {
                sm = getOrCreateStateMachine(device);
            }
            if (sm != null) {
                sm.sendMessage(A2dpStateMachine.MESSAGE_CONNECTION_STATE_CHANGED, state, reason);
            } else {
                Log.e(TAG, "onConnectionStateChangedFromNative(" + device + "): no state machine");
            }
        }
    }

    void onAudioStateChangedFromNative(BluetoothDevice device, int state) {
        if (!isAvailable()) {
            Log.w(TAG, "onAudioStateChangedFromNative(): service is not available");
            return;
        }
        synchronized (mStateMachines) {
            A2dpStateMachine sm = mStateMachines.get(requireNonNull(device));
            if (sm != null) {
                sm.sendMessage(A2dpStateMachine.MESSAGE_AUDIO_STATE_CHANGED, state);
            } else {
                Log.e(TAG, "onAudioStateChangedFromNative(" + device + "): no state machine");
            }
        }
    }

    void onCodecConfigChangedFromNative(BluetoothDevice device, BluetoothCodecStatus codecStatus) {
        if (!isAvailable()) {
            Log.w(TAG, "onCodecConfigChangedFromNative(): service is not available");
            return;
        }
        synchronized (mStateMachines) {
            A2dpStateMachine sm = mStateMachines.get(requireNonNull(device));
            if (sm != null) {
                sm.sendMessage(A2dpStateMachine.MESSAGE_CODEC_CONFIG_CHANGED, codecStatus);
            } else {
                Log.e(TAG, "onCodecConfigChangedFromNative(" + device + "): no state machine");
            }
        }
    }

    void onAudioDelayReportedFromNative(BluetoothDevice device, int audioDelay) {
        if (!isAvailable()) {
            Log.w(TAG, "onAudioDelayReportedFromNative(): service is not available");
            return;
        }
        synchronized (mStateMachines) {
            A2dpStateMachine sm = mStateMachines.get(requireNonNull(device));
            if (sm != null) {
                sm.sendMessage(A2dpStateMachine.MESSAGE_AUDIO_DELAY_REPORTED, audioDelay);
            } else {
                Log.e(TAG, "onAudioDelayReportedFromNative(" + device + "): no state machine");
            }
        }
    }

    /**
     * The codec configuration for a device has been updated.
     *
     * @param device the remote device
     * @param codecStatus the new codec status
     * @param sameAudioFeedingParameters if true the audio feeding parameters haven't been changed
     */
    @VisibleForTesting
    public void codecConfigUpdated(
            BluetoothDevice device,
            BluetoothCodecStatus codecStatus,
            boolean sameAudioFeedingParameters) {
        // Log codec config and capability metrics
        BluetoothCodecConfig codecConfig = codecStatus.getCodecConfig();
        int metricId = getAdapterService().getMetricId(device);
        BluetoothStatsLog.write(
                BluetoothStatsLog.BLUETOOTH_A2DP_CODEC_CONFIG_CHANGED,
                getAdapterService().obfuscateAddress(device),
                codecConfig.getCodecType(),
                codecConfig.getCodecPriority(),
                codecConfig.getSampleRate(),
                codecConfig.getBitsPerSample(),
                codecConfig.getChannelMode(),
                codecConfig.getCodecSpecific1(),
                codecConfig.getCodecSpecific2(),
                codecConfig.getCodecSpecific3(),
                codecConfig.getCodecSpecific4(),
                metricId);
        List<BluetoothCodecConfig> codecCapabilities =
                codecStatus.getCodecsSelectableCapabilities();
        for (BluetoothCodecConfig codecCapability : codecCapabilities) {
            BluetoothStatsLog.write(
                    BluetoothStatsLog.BLUETOOTH_A2DP_CODEC_CAPABILITY_CHANGED,
                    getAdapterService().obfuscateAddress(device),
                    codecCapability.getCodecType(),
                    codecCapability.getCodecPriority(),
                    codecCapability.getSampleRate(),
                    codecCapability.getBitsPerSample(),
                    codecCapability.getChannelMode(),
                    codecConfig.getCodecSpecific1(),
                    codecConfig.getCodecSpecific2(),
                    codecConfig.getCodecSpecific3(),
                    codecConfig.getCodecSpecific4(),
                    metricId);
        }

        broadcastCodecConfig(device, codecStatus);

        // Inform the Audio Service about the codec configuration change,
        // so the Audio Service can reset accordingly the audio feeding
        // parameters in the Audio HAL to the Bluetooth stack.
        // Until we are able to detect from device_port_proxy if the config has changed or not,
        // the Bluetooth stack can only disable the audio session and need to ask audioManager to
        // restart the session even if feeding parameter are the same. (sameAudioFeedingParameters
        // is left unused until there)
        if (isActiveDevice(device)) {
            mAudioManager.handleBluetoothActiveDeviceChanged(
                    device, device, BluetoothProfileConnectionInfo.createA2dpInfo(false, -1));
        }
    }

    private A2dpStateMachine getOrCreateStateMachine(BluetoothDevice device) {
        if (device == null) {
            Log.e(TAG, "getOrCreateStateMachine failed: device cannot be null");
            return null;
        }
        synchronized (mStateMachines) {
            A2dpStateMachine sm = mStateMachines.get(device);
            if (sm != null) {
                return sm;
            }
            // Limit the maximum number of state machines to avoid DoS attack
            if (mStateMachines.size() >= MAX_A2DP_STATE_MACHINES) {
                Log.e(
                        TAG,
                        "Maximum number of A2DP state machines reached: "
                                + MAX_A2DP_STATE_MACHINES);
                return null;
            }
            Log.d(TAG, "Creating a new state machine for " + device);
            sm = new A2dpStateMachine(this, device, mNativeInterface, mA2dpOffloadEnabled, mLooper);
            mStateMachines.put(device, sm);
            return sm;
        }
    }

    private static boolean isA2dpOutput(AudioDeviceInfo deviceInfo) {
        return deviceInfo.getType() == AudioDeviceInfo.TYPE_BLUETOOTH_A2DP && deviceInfo.isSink();
    }

    private boolean hasA2dpOutput(BluetoothDevice device) {
        AudioDeviceInfo[] outputs = mAudioManager.getDevices(AudioManager.GET_DEVICES_OUTPUTS);
        if (outputs == null) {
            return false;
        }
        for (AudioDeviceInfo output : outputs) {
            if (isA2dpOutput(output)
                    && device.getAddress().equalsIgnoreCase(output.getAddress())) {
                return true;
            }
        }
        return false;
    }

    private class CodecPreferenceAudioDeviceCallback extends AudioDeviceCallback {
        @Override
        public void onAudioDevicesAdded(AudioDeviceInfo[] addedDevices) {
            for (AudioDeviceInfo added : addedDevices) {
                if (!isA2dpOutput(added)) {
                    continue;
                }
                mCodecReplays.forEach(
                        (device, replay) -> {
                            if (device.getAddress().equalsIgnoreCase(added.getAddress())) {
                                // Queue behind any in-progress output query.
                                executeCodecReplay(() -> resumeCodecReplay(device, replay));
                            }
                        });
            }
        }
    }

    private void resumeCodecReplay(BluetoothDevice device, CodecReplay replay) {
        if (replay.manual != null) {
            applyManualRequest(device, replay);
            return;
        }
        if (replay.deferredCodec) {
            applyCodecIdPreference(device, replay);
        }
        if (replay.deferredUhq) {
            requestSscUhq(device, replay);
        }
    }

    /* Notifications of audio device connection/disconnection events. */
    private class AudioManagerAudioDeviceCallback extends AudioDeviceCallback {
        @Override
        public void onAudioDevicesAdded(AudioDeviceInfo[] addedDevices) {
            if (Flags.admCentralizeActiveDeviceHandling()) {
                throw new IllegalStateException("admCentralizeActiveDeviceHandling");
            }
            synchronized (mStateMachines) {
                for (AudioDeviceInfo deviceInfo : addedDevices) {
                    if (deviceInfo.getType() != AudioDeviceInfo.TYPE_BLUETOOTH_A2DP) {
                        continue;
                    }

                    String address = deviceInfo.getAddress();
                    if (address.equals("00:00:00:00:00:00")) {
                        continue;
                    }

                    byte[] addressBytes = Util.getBytesFromAddress(address);
                    BluetoothDevice device = getAdapterService().getDeviceFromByte(addressBytes);

                    Log.d(
                            TAG,
                            " onAudioDevicesAdded: "
                                    + device
                                    + ", device type: "
                                    + deviceInfo.getType());

                    /* Don't expose already exposed active device */
                    if (device.equals(mExposedActiveDevice)) {
                        Log.d(TAG, " onAudioDevicesAdded: " + device + " is already exposed");
                        return;
                    }

                    if (!device.equals(mActiveDevice)) {
                        Log.e(
                                TAG,
                                "Added device does not match to the one activated here. ("
                                        + device
                                        + " != "
                                        + mActiveDevice
                                        + " / "
                                        + mActiveDevice
                                        + ")");
                        continue;
                    }

                    mExposedActiveDevice = device;
                    updateAndBroadcastActiveDevice(device);
                    return;
                }
            }
        }

        @Override
        public void onAudioDevicesRemoved(AudioDeviceInfo[] removedDevices) {
            if (Flags.admCentralizeActiveDeviceHandling()) {
                throw new IllegalStateException("admCentralizeActiveDeviceHandling");
            }
            synchronized (mStateMachines) {
                for (AudioDeviceInfo deviceInfo : removedDevices) {
                    if (deviceInfo.getType() != AudioDeviceInfo.TYPE_BLUETOOTH_A2DP) {
                        continue;
                    }

                    String address = deviceInfo.getAddress();
                    if (address.equals("00:00:00:00:00:00")) {
                        continue;
                    }

                    mExposedActiveDevice = null;

                    Log.d(
                            TAG,
                            " onAudioDevicesRemoved: "
                                    + address
                                    + ", device type: "
                                    + deviceInfo.getType()
                                    + ", mActiveDevice: "
                                    + mActiveDevice);
                }
            }
        }
    }

    /**
     * Handle when AudioManager add audio device.
     *
     * @param device added audio device
     * @return true if the exposed active device changed, otherwise false
     */
    public boolean handleAudioDeviceAdded(BluetoothDevice device) {
        if (!Flags.admCentralizeActiveDeviceHandling()) {
            return false;
        }
        synchronized (mStateMachines) {
            /* Don't expose already exposed active device */
            if (device.equals(mExposedActiveDevice)) {
                Log.d(TAG, " onAudioDevicesAdded: " + device + " is already exposed");
                return false;
            }

            if (!device.equals(mActiveDevice)) {
                Log.e(
                        TAG,
                        "Added device does not match to the one activated here. ("
                                + device
                                + " != "
                                + mActiveDevice
                                + ")");
                return false;
            }

            mExposedActiveDevice = device;
            updateAndBroadcastActiveDevice(device);
        }
        return true;
    }

    /** Handle when AudioManager remove audio device. */
    public void handleAudioDeviceRemoved() {
        if (!Flags.admCentralizeActiveDeviceHandling()) {
            return;
        }
        synchronized (mStateMachines) {
            mExposedActiveDevice = null;
        }
    }

    @VisibleForTesting
    void updateAndBroadcastActiveDevice(BluetoothDevice device) {
        Log.d(TAG, "updateAndBroadcastActiveDevice(" + device + ")");
        getAdapterService().handleActiveDeviceChange(getProfileId(), device);

        BluetoothStatsLog.write(
                BluetoothStatsLog.BLUETOOTH_ACTIVE_DEVICE_CHANGED,
                getProfileId(),
                getAdapterService().obfuscateAddress(device),
                getAdapterService().getMetricId(device));

        Intent intent = new Intent(BluetoothA2dp.ACTION_ACTIVE_DEVICE_CHANGED);
        intent.putExtra(BluetoothDevice.EXTRA_DEVICE, device);
        intent.addFlags(
                Intent.FLAG_RECEIVER_REGISTERED_ONLY_BEFORE_BOOT
                        | Intent.FLAG_RECEIVER_INCLUDE_BACKGROUND);
        sendBroadcast(intent, BLUETOOTH_CONNECT, Util.getTempBroadcastBundle());
    }

    private void broadcastCodecConfig(BluetoothDevice device, BluetoothCodecStatus codecStatus) {
        Log.d(TAG, "broadcastCodecConfig(" + device + "): " + codecStatus);
        Intent intent = new Intent(BluetoothA2dp.ACTION_CODEC_CONFIG_CHANGED);
        intent.putExtra(BluetoothCodecStatus.EXTRA_CODEC_STATUS, codecStatus);
        intent.putExtra(BluetoothDevice.EXTRA_DEVICE, device);
        intent.addFlags(
                Intent.FLAG_RECEIVER_REGISTERED_ONLY_BEFORE_BOOT
                        | Intent.FLAG_RECEIVER_INCLUDE_BACKGROUND);
        sendBroadcast(intent, BLUETOOTH_CONNECT, Util.getTempBroadcastBundle());
    }

    @Override
    public void handleBondStateChanged(
            BluetoothDevice device, int fromState, int toState, int transport) {
        mHandler.post(() -> bondStateChanged(device, toState, transport));
    }

    /**
     * Process a change in the bonding state for a device.
     *
     * @param device the device whose bonding state has changed
     * @param bondState the new bond state for the device. Possible values are: {@link
     *     BluetoothDevice#BOND_NONE}, {@link BluetoothDevice#BOND_BONDING}, {@link
     *     BluetoothDevice#BOND_BONDED}.
     */
    @VisibleForTesting
    void bondStateChanged(BluetoothDevice device, int bondState, int transport) {
        Log.d(
                TAG,
                "Bond state changed for device: "
                        + device
                        + " state: "
                        + bondState
                        + " transport: "
                        + transport);
        // Remove state machine if the bonding for a device is removed
        if (bondState != BluetoothDevice.BOND_NONE
                || (Flags.manageBondsByTransport() && transport == BluetoothDevice.TRANSPORT_LE)) {
            return;
        }
        synchronized (mCodecReplays) {
            mCodecReplays.remove(device);
            getSscUhqPreferences().edit().remove(device.getAddress()).apply();
        }
        synchronized (mStateMachines) {
            A2dpStateMachine sm = mStateMachines.get(device);
            if (sm == null) {
                Log.d(TAG, "bondStateChanged: SM is null, return ");
                return;
            }
        }
        removeStateMachine(device);
    }

    private void removeStateMachine(BluetoothDevice device) {
        synchronized (mStateMachines) {
            A2dpStateMachine sm = mStateMachines.get(device);
            if (sm == null) {
                Log.w(
                        TAG,
                        "removeStateMachine: device " + device + " does not have a state machine");
                return;
            }
            Log.i(TAG, "removeStateMachine: removing state machine for device: " + device);
            sm.doQuit();
            mStateMachines.remove(device);
            mCodecReplays.remove(device);
        }
    }

    /**
     * Update and initiate optional codec status change to native.
     *
     * @param device the device to change optional codec status
     */
    @VisibleForTesting
    public void updateOptionalCodecsSupport(BluetoothDevice device) {
        int previousSupport = getSupportsOptionalCodecs(device);
        boolean supportsOptional = false;
        boolean hasMandatoryCodec = false;

        synchronized (mStateMachines) {
            A2dpStateMachine sm = mStateMachines.get(device);
            if (sm == null) {
                return;
            }
            BluetoothCodecStatus codecStatus = sm.getCodecStatus();
            if (codecStatus != null) {
                for (BluetoothCodecConfig config : codecStatus.getCodecsSelectableCapabilities()) {
                    if (config.isMandatoryCodec()) {
                        hasMandatoryCodec = true;
                    } else {
                        supportsOptional = true;
                    }
                }
            }
        }
        if (!hasMandatoryCodec) {
            // Mandatory codec(SBC) is not selectable. It could be caused by the remote device
            // select codec before native finish get codec capabilities. Stop use this codec
            // status as the reference to support/enable optional codecs.
            Log.i(TAG, "updateOptionalCodecsSupport: Mandatory codec is not selectable.");
            return;
        }

        if (previousSupport == BluetoothA2dp.OPTIONAL_CODECS_SUPPORT_UNKNOWN
                || supportsOptional
                        != (previousSupport == BluetoothA2dp.OPTIONAL_CODECS_SUPPORTED)) {
            setSupportsOptionalCodecs(device, supportsOptional);
        }
        if (supportsOptional) {
            int enabled;
            // Keep reconnect from writing back a preference read before an explicit HD change.
            synchronized (mCodecReplays) {
                enabled = getOptionalCodecsEnabled(device);
                boolean unknown = enabled == BluetoothA2dp.OPTIONAL_CODECS_PREF_UNKNOWN;
                if (unknown || Flags.a2dpMergeOptionalCodecsEnableDisableApi()) {
                    if (unknown) {
                        enabled = BluetoothA2dp.OPTIONAL_CODECS_PREF_ENABLED;
                    }
                    getStorage().setA2dpOptionalCodecsEnabled(device, enabled);
                }
            }
            applyOptionalCodecsEnabled(device, enabled);
            CodecReplay replay = mCodecReplays.get(device);
            if (replay != null
                    && getStorage().getA2dpCodecIdPreference(device)
                            != BluetoothStorageManager.CODEC_ID_PREFERENCE_NONE) {
                executeCodecReplay(() -> applyCodecIdPreference(device, replay));
            }
        }
    }

    /**
     * Re-selects the codec the user last chose for a device, if the peer still offers it. Codec
     * priorities do not survive a disconnection, so the choice has to be applied again every time
     * the peer reports its capabilities.
     *
     * <p>A codec change restarts the audio HAL session, which fails the output that AudioService is
     * adding. The choice therefore waits until AudioManager lists the output of the device.
     *
     * @param device is the remote bluetooth device
     */
    private void applyCodecIdPreference(BluetoothDevice device, CodecReplay replay) {
        replay.deferredCodec = false;
        if (replay.manual != null || !isCurrent(device, replay)) {
            return;
        }
        long codecId = getStorage().getA2dpCodecIdPreference(device);
        if (codecId == BluetoothStorageManager.CODEC_ID_PREFERENCE_NONE) {
            return;
        }
        BluetoothCodecStatus codecStatus = getCodecStatus(device);
        if (codecStatus == null) {
            return;
        }
        BluetoothCodecConfig current = codecStatus.getCodecConfig();
        if (current != null && hasCodecId(current, codecId)) {
            return;
        }
        BluetoothCodecConfig selectable =
                codecStatus.getCodecsSelectableCapabilities().stream()
                        .filter(config -> hasCodecId(config, codecId))
                        .findFirst()
                        .orElse(null);
        if (selectable == null) {
            Log.i(TAG, "applyCodecIdPreference: codec " + codecId + " is not selectable");
            return;
        }
        if (!hasA2dpOutput(device)) {
            replay.deferredCodec = true;
            return;
        }
        BluetoothCodecConfig request =
                new BluetoothCodecConfig.Builder()
                        .setExtendedCodecType(selectable.getExtendedCodecType())
                        .setCodecPriority(BluetoothCodecConfig.CODEC_PRIORITY_HIGHEST)
                        .build();
        if (isCurrent(device, replay)
                && mA2dpCodecConfig.setCodecConfigPreference(device, codecStatus, request)) {
            replay.deferredUhq = false;
        }
    }

    private static boolean hasCodecId(BluetoothCodecConfig config, long codecId) {
        BluetoothCodecType codecType = config.getExtendedCodecType();
        return codecType != null && codecType.getCodecId() == codecId;
    }

    /**
     * Check for low-latency codec support and inform AdapterService
     *
     * @param device device whose audio low latency will be allowed or disallowed
     */
    @VisibleForTesting
    public void updateLowLatencyAudioSupport(BluetoothDevice device) {
        synchronized (mStateMachines) {
            A2dpStateMachine sm = mStateMachines.get(device);
            if (sm == null) {
                return;
            }
            BluetoothCodecStatus codecStatus = sm.getCodecStatus();
            boolean lowLatencyAudioAllow = false;
            BluetoothCodecConfig lowLatencyCodec =
                    new BluetoothCodecConfig.Builder()
                            .setCodecType(SOURCE_CODEC_TYPE_OPUS) // remove in U
                            .build();

            if (codecStatus != null
                    && codecStatus.isCodecConfigSelectable(lowLatencyCodec)
                    && getOptionalCodecsEnabled(device)
                            == BluetoothA2dp.OPTIONAL_CODECS_PREF_ENABLED) {
                lowLatencyAudioAllow = true;
            }
            getAdapterService().allowLowLatencyAudio(lowLatencyAudioAllow, device);
        }
    }

    void handleConnectionStateChanged(BluetoothDevice device, int fromState, int toState) {
        // Invalidate before the next codec event, even if the handler runs after reconnect.
        if (device != null && fromState != toState && toState == STATE_DISCONNECTED) {
            mCodecReplays.remove(device);
        }
        CodecReplay replay =
                device != null && fromState != toState && toState == STATE_CONNECTED
                        ? mCodecReplays.get(device)
                        : null;
        mHandler.post(
                () -> {
                    connectionStateChanged(device, fromState, toState);
                    if (replay != null && mCodecReplays.get(device) == replay) {
                        BluetoothCodecStatus status = getCodecStatus(device);
                        if (status != null && isSscCodec(status.getCodecConfig())) {
                            queueSscUhq(device, replay, status);
                        }
                    }
                });
    }

    void connectionStateChanged(BluetoothDevice device, int fromState, int toState) {
        if (!isAvailable()) {
            Log.w(TAG, "connectionStateChanged: service is not available");
            return;
        }

        if ((device == null) || (fromState == toState)) {
            return;
        }
        // Set the active device if only one connected device is supported and it was connected
        if (toState == STATE_CONNECTED && (mMaxConnectedAudioDevices == 1)) {
            setActiveDevice(device);
        }
        // When disconnected, ActiveDeviceManager will call setActiveDevice(null)

        // Check if the device is disconnected - if unbond, remove the state machine
        if (toState == STATE_DISCONNECTED) {
            if (getAdapterService().getBondState(device) == BluetoothDevice.BOND_NONE) {
                removeStateMachine(device);
            }
        }
        getAdapterService()
                .getProfileManager()
                .getAvrcpTarget()
                .ifPresent(
                        avrcpTarget ->
                                avrcpTarget.handleA2dpConnectionStateChanged(device, toState));
        getAdapterService()
                .notifyProfileConnectionStateChangeToScan(getProfileId(), fromState, toState);
        getAdapterService()
                .handleProfileConnectionStateChange(getProfileId(), device, fromState, toState);
        mActiveDeviceManager.profileConnectionStateChanged(
                getProfileId(), device, fromState, toState);
        getAdapterService()
                .getSilenceDeviceManager()
                .a2dpConnectionStateChanged(device, fromState, toState);
        getAdapterService()
                .updateProfileConnectionAdapterProperties(
                        device, getProfileId(), toState, fromState);
    }

    /** Retrieves the most recently connected device in the A2DP connected devices list. */
    public BluetoothDevice getFallbackDevice() {
        return getStorage().getMostRecentlyConnectedDeviceInList(getConnectedDevices());
    }

    @Override
    public void dump(StringBuilder sb) {
        super.dump(sb);
        synchronized (mStateMachines) {
            ProfileService.println(sb, "mActiveDevice: " + mActiveDevice);
        }
        ProfileService.println(sb, "mMaxConnectedAudioDevices: " + mMaxConnectedAudioDevices);
        ProfileService.println(sb, "codecConfigPriorities:");
        for (BluetoothCodecConfig codecConfig : mA2dpCodecConfig.codecConfigPriorities()) {
            ProfileService.println(
                    sb,
                    "  "
                            + codecConfig.getExtendedCodecType().getCodecName()
                            + ": "
                            + codecConfig.getCodecPriority());
        }
        ProfileService.println(sb, "mA2dpOffloadEnabled: " + mA2dpOffloadEnabled);
        if (mA2dpOffloadEnabled) {
            ProfileService.println(sb, "codecConfigOffloading:");
            for (BluetoothCodecConfig codecConfig : mA2dpCodecConfig.codecConfigOffloading()) {
                ProfileService.println(sb, "  " + codecConfig);
            }
        }
        for (A2dpStateMachine sm : mStateMachines.values()) {
            sm.dump(sb);
        }
    }

    /**
     * Sends the preferred audio profile change requested from a call to {@link
     * BluetoothAdapter#setPreferredAudioProfiles(BluetoothDevice, Bundle)} to the audio framework
     * to apply the change. The audio framework will call {@link
     * BluetoothAdapter#notifyActiveDeviceChangeApplied(BluetoothDevice)} once the change is
     * successfully applied.
     *
     * @return the number of requests sent to the audio framework
     */
    public int sendPreferredAudioProfileChangeToAudioFramework() {
        synchronized (mStateMachines) {
            if (mActiveDevice == null) {
                Log.e(TAG, "sendPreferredAudioProfileChangeToAudioFramework: no active device");
                return 0;
            }
            mAudioManager.handleBluetoothActiveDeviceChanged(
                    mActiveDevice,
                    mActiveDevice,
                    BluetoothProfileConnectionInfo.createA2dpInfo(false, -1));
            return 1;
        }
    }
}
