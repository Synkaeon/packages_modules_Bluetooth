/*
 * Copyright (C) 2018 The Android Open Source Project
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

import static android.bluetooth.BluetoothProfile.CONNECTION_POLICY_ALLOWED;
import static android.bluetooth.BluetoothProfile.CONNECTION_POLICY_FORBIDDEN;
import static android.bluetooth.BluetoothProfile.CONNECTION_POLICY_UNKNOWN;
import static android.bluetooth.BluetoothProfile.STATE_CONNECTED;
import static android.bluetooth.BluetoothProfile.STATE_CONNECTING;
import static android.bluetooth.BluetoothProfile.STATE_DISCONNECTED;
import static android.bluetooth.BluetoothProfile.STATE_DISCONNECTING;
import static android.platform.test.flag.junit.DeviceFlagsValueProvider.createCheckFlagsRule;

import static androidx.test.espresso.intent.matcher.IntentMatchers.hasAction;
import static androidx.test.espresso.intent.matcher.IntentMatchers.hasExtra;

import static com.android.bluetooth.TestUtils.getTestDevice;
import static com.android.bluetooth.TestUtils.mockProfiles;

import static com.google.common.truth.Truth.assertThat;

import static org.mockito.ArgumentMatchers.any;
import static org.mockito.ArgumentMatchers.anyBoolean;
import static org.mockito.ArgumentMatchers.anyLong;
import static org.mockito.ArgumentMatchers.argThat;
import static org.mockito.ArgumentMatchers.eq;
import static org.mockito.ArgumentMatchers.isNull;
import static org.mockito.Mockito.atLeast;
import static org.mockito.Mockito.clearInvocations;
import static org.mockito.Mockito.doAnswer;
import static org.mockito.Mockito.doReturn;
import static org.mockito.Mockito.inOrder;
import static org.mockito.Mockito.never;
import static org.mockito.Mockito.timeout;
import static org.mockito.Mockito.times;
import static org.mockito.Mockito.verify;

import android.bluetooth.BluetoothA2dp;
import android.bluetooth.BluetoothCodecConfig;
import android.bluetooth.BluetoothCodecStatus;
import android.bluetooth.BluetoothCodecType;
import android.bluetooth.BluetoothDevice;
import android.bluetooth.BluetoothProfile;
import android.bluetooth.BluetoothStatusCodes;
import android.bluetooth.BluetoothUuid;
import android.companion.CompanionDeviceManager;
import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.media.AudioDeviceCallback;
import android.media.AudioDeviceInfo;
import android.media.AudioManager;
import android.media.BluetoothProfileConnectionInfo;
import android.os.Handler;
import android.os.Looper;
import android.os.ParcelUuid;
import android.platform.test.flag.junit.CheckFlagsRule;
import android.platform.test.flag.junit.SetFlagsRule;

import androidx.test.filters.MediumTest;
import androidx.test.platform.app.InstrumentationRegistry;

import com.android.bluetooth.TestLooper;
import com.android.bluetooth.TestUtils;
import com.android.bluetooth.avrcp.AvrcpTargetService;
import com.android.bluetooth.btservice.ActiveDeviceManager;
import com.android.bluetooth.btservice.SilenceDeviceManager;
import com.android.bluetooth.flags.Flags;
import com.android.bluetooth.storage.BaseRealStorageManagerTest;
import com.android.bluetooth.storage.BluetoothStorageManager;
import com.android.tests.bluetooth.BluetoothTestRunner;
import com.android.tests.bluetooth.FlagsWrapper;
import com.android.tests.bluetooth.MockitoRule;

import org.hamcrest.Matcher;
import org.hamcrest.core.AllOf;
import org.junit.After;
import org.junit.Before;
import org.junit.Rule;
import org.junit.Test;
import org.junit.runner.RunWith;
import org.mockito.ArgumentCaptor;
import org.mockito.InOrder;
import org.mockito.Mock;
import org.mockito.hamcrest.MockitoHamcrest;
import org.mockito.verification.VerificationMode;

import platform.test.runner.parameterized.Parameters;

import java.time.Duration;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;

/** Test cases for {@link A2dpService}. */
@MediumTest
@RunWith(BluetoothTestRunner.class)
public class A2dpServiceTest extends BaseRealStorageManagerTest {
    @Rule public final CheckFlagsRule mCheckFlagsRule = createCheckFlagsRule();
    @Rule public final SetFlagsRule mSetFlagsRule;
    @Rule public final MockitoRule mMockitoRule = new MockitoRule();

    @Mock private A2dpNativeInterface mMockNativeInterface;
    @Mock private ActiveDeviceManager mActiveDeviceManager;
    @Mock private AudioDeviceInfo mA2dpOutput;
    @Mock private AudioManager mAudioManager;
    @Mock private AvrcpTargetService mAvrcpTargetService;
    @Mock private SilenceDeviceManager mSilenceDeviceManager;

    private static final int MAX_CONNECTED_AUDIO_DEVICES = 5;
    private static final Duration TIMEOUT = Duration.ofSeconds(1);
    private static final String SSC_UHQ_PREFERENCE_FILE = "a2dp_ssc_uhq";
    private static final long SSC_UHQ_ON = 2001;
    private static final long SSC_UHQ_OFF = 2000;
    // Native codec type of SSC, as in A2dpCodecConfig
    private static final int SSC_NATIVE_CODEC_TYPE = 11;

    private final BluetoothDevice mDevice = getTestDevice(5);
    private final CompanionDeviceManager mCompanionDeviceManager =
            InstrumentationRegistry.getInstrumentation()
                    .getContext()
                    .getSystemService(CompanionDeviceManager.class);

    private InOrder mInOrder;
    private TestLooper mLooper;
    private A2dpService mA2dpService;
    private int mExpectedEnableStorageCalls;
    private int mExpectedDisableStorageCalls;
    private Context mDeviceProtectedContext;

    @Parameters(name = "{0}")
    public static List<FlagsWrapper> getParams() {
        return FlagsWrapper.progressionOf();
    }

    public A2dpServiceTest(FlagsWrapper flags) {
        mSetFlagsRule = new SetFlagsRule(flags.getFlags());
    }

    @Before
    public void setUp() throws Exception {
        mInOrder = inOrder(mAdapterService);
        mLooper = new TestLooper();

        TestUtils.mockGetSystemService(mAdapterService, AudioManager.class, mAudioManager);
        setA2dpOutput(mDevice);
        doReturn((long) BluetoothStorageManager.CODEC_ID_PREFERENCE_NONE)
                .when(mStorage)
                .getA2dpCodecIdPreference(any(BluetoothDevice.class));
        doReturn(BluetoothA2dp.OPTIONAL_CODECS_PREF_UNKNOWN)
                .when(mStorage)
                .getA2dpOptionalCodecsEnabled(any(BluetoothDevice.class));
        doReturn(InstrumentationRegistry.getInstrumentation().getContext().getResources())
                .when(mAdapterService)
                .getResources();
        mockProfiles(mAdapterService, mAvrcpTargetService);

        if (Looper.myLooper() == null) {
            Looper.prepare();
        }

        doReturn(true).when(mAdapterService).isA2dpOffloadEnabled();
        doReturn(MAX_CONNECTED_AUDIO_DEVICES).when(mAdapterService).getMaxConnectedAudioDevices();
        doReturn(false).when(mAdapterService).isQuietModeEnabled();
        doReturn(mSilenceDeviceManager).when(mAdapterService).getSilenceDeviceManager();

        mDeviceProtectedContext =
                InstrumentationRegistry.getInstrumentation()
                        .getContext()
                        .createDeviceProtectedStorageContext();
        doReturn(mDeviceProtectedContext)
                .when(mAdapterService)
                .createDeviceProtectedStorageContext();
        getSscUhqPreferences().edit().clear().commit();

        mA2dpService =
                new A2dpService(
                        mAdapterService,
                        mStorage,
                        mMockNativeInterface,
                        mActiveDeviceManager,
                        mCompanionDeviceManager,
                        mLooper.getLooper());
        mA2dpService.setAvailable(true);
        // Automatic codec replays run in place, so the verifications stay synchronous.
        mA2dpService.setSscUhqExecutor(Runnable::run);

        // Get a device for testing
        doReturn(BluetoothDevice.BOND_BONDED)
                .when(mAdapterService)
                .getBondState(any(BluetoothDevice.class));
        doReturn(new ParcelUuid[] {BluetoothUuid.A2DP_SINK})
                .when(mAdapterService)
                .getRemoteUuids(any(BluetoothDevice.class));
    }

    @After
    public void tearDown() {
        assertThat(mLooper.dispatchAll()).isEqualTo(0);
        mA2dpService.cleanup();
        getSscUhqPreferences().edit().clear().commit();
    }

    @SafeVarargs
    private void verifyIntentSent(Matcher<Intent>... matchers) {
        mInOrder.verify(mAdapterService, timeout(TIMEOUT.toMillis() * 2))
                .sendBroadcast(MockitoHamcrest.argThat(AllOf.allOf(matchers)), any(), any());
    }

    private void verifyConnectionStateIntent(BluetoothDevice device, int newState, int prevState) {
        verifyIntentSent(
                hasAction(BluetoothA2dp.ACTION_CONNECTION_STATE_CHANGED),
                hasExtra(BluetoothDevice.EXTRA_DEVICE, device),
                hasExtra(BluetoothProfile.EXTRA_STATE, newState),
                hasExtra(BluetoothProfile.EXTRA_PREVIOUS_STATE, prevState));
    }

    private void verifyConnectionStateIntentWithReason(
            BluetoothDevice device, int newState, int prevState, int reason) {
        verifyIntentSent(
                hasAction(BluetoothA2dp.ACTION_CONNECTION_STATE_CHANGED),
                hasExtra(BluetoothDevice.EXTRA_DEVICE, device),
                hasExtra(BluetoothProfile.EXTRA_STATE, newState),
                hasExtra(BluetoothProfile.EXTRA_PREVIOUS_STATE, prevState),
                hasExtra(BluetoothA2dp.EXTRA_DISCONNECTED_REASON, reason));
    }

    @Test
    public void testStopA2dpService() {
        // Prepare: connect and set active device
        doReturn(true).when(mMockNativeInterface).setActiveDevice(any(BluetoothDevice.class));
        connectDevice(mDevice);
        assertThat(mA2dpService.setActiveDevice(mDevice)).isTrue();
        verify(mMockNativeInterface).setActiveDevice(mDevice);

        mA2dpService.cleanup();
        dispatchAtLeastOneMessage();

        // Verify that the intent CONNECTION_STATE_CHANGED is generated
        // for the existing connections.
        verifyConnectionStateIntent(mDevice, STATE_DISCONNECTED, STATE_CONNECTED);

        // Verify that setActiveDevice(null) was called during shutdown
        verify(mMockNativeInterface).setActiveDevice(null);
    }

    /** Test get priority for BluetoothDevice */
    @Test
    public void testGetPriority() {
        doReturn(CONNECTION_POLICY_UNKNOWN)
                .when(mAdapterService)
                .getProfileConnectionPolicy(mDevice, BluetoothProfile.A2DP);
        assertThat(mA2dpService.getConnectionPolicy(mDevice)).isEqualTo(CONNECTION_POLICY_UNKNOWN);

        doReturn(CONNECTION_POLICY_FORBIDDEN)
                .when(mAdapterService)
                .getProfileConnectionPolicy(mDevice, BluetoothProfile.A2DP);
        assertThat(mA2dpService.getConnectionPolicy(mDevice))
                .isEqualTo(CONNECTION_POLICY_FORBIDDEN);

        doReturn(CONNECTION_POLICY_ALLOWED)
                .when(mAdapterService)
                .getProfileConnectionPolicy(mDevice, BluetoothProfile.A2DP);
        assertThat(mA2dpService.getConnectionPolicy(mDevice)).isEqualTo(CONNECTION_POLICY_ALLOWED);
    }

    /** Test okToConnect method using various test cases */
    @Test
    public void testOkToConnect() {
        int badPriorityValue = 1024;
        int badBondState = 42;
        testOkToConnectCase(mDevice, BluetoothDevice.BOND_NONE, CONNECTION_POLICY_UNKNOWN, true);
        testOkToConnectCase(mDevice, BluetoothDevice.BOND_NONE, CONNECTION_POLICY_FORBIDDEN, false);
        testOkToConnectCase(mDevice, BluetoothDevice.BOND_NONE, CONNECTION_POLICY_ALLOWED, true);
        testOkToConnectCase(mDevice, BluetoothDevice.BOND_NONE, badPriorityValue, false);
        testOkToConnectCase(mDevice, BluetoothDevice.BOND_BONDING, CONNECTION_POLICY_UNKNOWN, true);
        testOkToConnectCase(
                mDevice, BluetoothDevice.BOND_BONDING, CONNECTION_POLICY_FORBIDDEN, false);
        testOkToConnectCase(mDevice, BluetoothDevice.BOND_BONDING, CONNECTION_POLICY_ALLOWED, true);
        testOkToConnectCase(mDevice, BluetoothDevice.BOND_BONDING, badPriorityValue, false);
        testOkToConnectCase(mDevice, BluetoothDevice.BOND_BONDED, CONNECTION_POLICY_UNKNOWN, true);
        testOkToConnectCase(
                mDevice, BluetoothDevice.BOND_BONDED, CONNECTION_POLICY_FORBIDDEN, false);
        testOkToConnectCase(mDevice, BluetoothDevice.BOND_BONDED, CONNECTION_POLICY_ALLOWED, true);
        testOkToConnectCase(mDevice, BluetoothDevice.BOND_BONDED, badPriorityValue, false);
        testOkToConnectCase(mDevice, badBondState, CONNECTION_POLICY_UNKNOWN, true);
        testOkToConnectCase(mDevice, badBondState, CONNECTION_POLICY_FORBIDDEN, false);
        testOkToConnectCase(mDevice, badBondState, CONNECTION_POLICY_ALLOWED, true);
        testOkToConnectCase(mDevice, badBondState, badPriorityValue, false);
    }

    /** Test that an outgoing connection to device that does not have A2DP Sink UUID is rejected */
    @Test
    public void testOutgoingConnectMissingAudioSinkUuid() {
        // Update the device priority so okToConnect() returns true
        doReturn(CONNECTION_POLICY_ALLOWED)
                .when(mAdapterService)
                .getProfileConnectionPolicy(mDevice, BluetoothProfile.A2DP);
        doReturn(true).when(mMockNativeInterface).connectA2dp(any(BluetoothDevice.class));
        doReturn(true).when(mMockNativeInterface).disconnectA2dp(any(BluetoothDevice.class));

        // Return AudioSource UUID instead of AudioSink
        doReturn(new ParcelUuid[] {BluetoothUuid.A2DP_SOURCE})
                .when(mAdapterService)
                .getRemoteUuids(any(BluetoothDevice.class));

        // Send a connect request
        assertThat(mA2dpService.connect(mDevice)).isFalse();
    }

    /** Test that an outgoing connection to device with PRIORITY_OFF is rejected */
    @Test
    public void testOutgoingConnectPriorityOff() {
        doReturn(true).when(mMockNativeInterface).connectA2dp(any(BluetoothDevice.class));
        doReturn(true).when(mMockNativeInterface).disconnectA2dp(any(BluetoothDevice.class));

        // Set the device priority to PRIORITY_OFF so connect() should fail
        doReturn(CONNECTION_POLICY_FORBIDDEN)
                .when(mAdapterService)
                .getProfileConnectionPolicy(mDevice, BluetoothProfile.A2DP);

        // Send a connect request
        assertThat(mA2dpService.connect(mDevice)).isFalse();
    }

    /** Test that an outgoing connection times out */
    @Test
    public void testOutgoingConnectTimeout() {
        // Update the device priority so okToConnect() returns true
        doReturn(CONNECTION_POLICY_ALLOWED)
                .when(mAdapterService)
                .getProfileConnectionPolicy(mDevice, BluetoothProfile.A2DP);
        doReturn(true).when(mMockNativeInterface).connectA2dp(any(BluetoothDevice.class));
        doReturn(true).when(mMockNativeInterface).disconnectA2dp(any(BluetoothDevice.class));

        // Send a connect request
        assertThat(mA2dpService.connect(mDevice)).isTrue();
        dispatchAtLeastOneMessage();

        // Verify the connection state broadcast, and that we are in Connecting state
        verifyConnectionStateIntent(mDevice, STATE_CONNECTING, STATE_DISCONNECTED);
        assertThat(mA2dpService.getConnectionState(mDevice)).isEqualTo(STATE_CONNECTING);

        // Verify a timeout after 1sec.
        moveTimeForward(A2dpStateMachine.CONNECT_TIMEOUT.toMillis());
        dispatchAtLeastOneMessage();

        // Verify the connection state broadcast, and that we are in Disconnected state
        verifyConnectionStateIntent(mDevice, STATE_DISCONNECTED, STATE_CONNECTING);
        assertThat(mA2dpService.getConnectionState(mDevice)).isEqualTo(STATE_DISCONNECTED);
    }

    @Test
    public void testConnectionFailedWithReason() {
        // Update the device priority so okToConnect() returns true
        doReturn(CONNECTION_POLICY_ALLOWED)
                .when(mAdapterService)
                .getProfileConnectionPolicy(mDevice, BluetoothProfile.A2DP);
        doReturn(true).when(mMockNativeInterface).connectA2dp(any(BluetoothDevice.class));
        doReturn(true).when(mMockNativeInterface).disconnectA2dp(any(BluetoothDevice.class));

        // Send a connect request
        assertThat(mA2dpService.connect(mDevice)).isTrue();
        dispatchAtLeastOneMessage();

        // Verify the connection state broadcast, and that we are in Connecting state
        verifyConnectionStateIntent(mDevice, STATE_CONNECTING, STATE_DISCONNECTED);
        assertThat(mA2dpService.getConnectionState(mDevice)).isEqualTo(STATE_CONNECTING);

        // Send a connection failure message from native stack with a specific reason
        int nativeReason = 3; // BTA_AV_FAIL_STREAM
        int expectedReason = BluetoothStatusCodes.ERROR_STREAM_CONNECTION_FAILED;

        mA2dpService.onConnectionStateChangedFromNative(mDevice, STATE_DISCONNECTED, nativeReason);
        dispatchAtLeastOneMessage();

        // Verify the connection state broadcast with reason, and that we are in Disconnected state
        verifyConnectionStateIntentWithReason(
                mDevice, STATE_DISCONNECTED, STATE_CONNECTING, expectedReason);
        assertThat(mA2dpService.getConnectionState(mDevice)).isEqualTo(STATE_DISCONNECTED);
    }

    /** Test that an outgoing connection/disconnection succeeds */
    @Test
    public void testOutgoingConnectDisconnectSuccess() {
        // Update the device priority so okToConnect() returns true
        doReturn(CONNECTION_POLICY_ALLOWED)
                .when(mAdapterService)
                .getProfileConnectionPolicy(mDevice, BluetoothProfile.A2DP);
        doReturn(true).when(mMockNativeInterface).connectA2dp(any(BluetoothDevice.class));
        doReturn(true).when(mMockNativeInterface).disconnectA2dp(any(BluetoothDevice.class));

        // Send a connect request
        assertThat(mA2dpService.connect(mDevice)).isTrue();
        dispatchAtLeastOneMessage();

        // Verify the connection state broadcast, and that we are in Connecting state
        verifyConnectionStateIntent(mDevice, STATE_CONNECTING, STATE_DISCONNECTED);
        assertThat(mA2dpService.getConnectionState(mDevice)).isEqualTo(STATE_CONNECTING);

        // Send a message to trigger connection completed
        mA2dpService.onConnectionStateChangedFromNative(mDevice, STATE_CONNECTED, 0);
        dispatchAtLeastOneMessage();

        // Verify the connection state broadcast, and that we are in Connected state
        verifyConnectionStateIntent(mDevice, STATE_CONNECTED, STATE_CONNECTING);
        assertThat(mA2dpService.getConnectionState(mDevice)).isEqualTo(STATE_CONNECTED);

        // Verify the list of connected devices
        assertThat(mA2dpService.getConnectedDevices()).contains(mDevice);

        // Send a disconnect request
        assertThat(mA2dpService.disconnect(mDevice)).isTrue();
        dispatchAtLeastOneMessage();

        // Verify the connection state broadcast, and that we are in Disconnecting state
        verifyConnectionStateIntent(mDevice, STATE_DISCONNECTING, STATE_CONNECTED);
        assertThat(mA2dpService.getConnectionState(mDevice)).isEqualTo(STATE_DISCONNECTING);

        // Send a message to trigger disconnection completed
        mA2dpService.onConnectionStateChangedFromNative(mDevice, STATE_DISCONNECTED, 0);
        dispatchAtLeastOneMessage();

        // Verify the connection state broadcast, and that we are in Disconnected state
        verifyConnectionStateIntent(mDevice, STATE_DISCONNECTED, STATE_DISCONNECTING);
        assertThat(mA2dpService.getConnectionState(mDevice)).isEqualTo(STATE_DISCONNECTED);

        // Verify the list of connected devices
        assertThat(mA2dpService.getConnectedDevices()).doesNotContain(mDevice);
    }

    /** Test that an outgoing connection/disconnection succeeds */
    @Test
    public void testMaxConnectDevices() {
        BluetoothDevice[] testDevices = new BluetoothDevice[MAX_CONNECTED_AUDIO_DEVICES];
        BluetoothDevice extraTestDevice;

        doReturn(true).when(mMockNativeInterface).connectA2dp(any(BluetoothDevice.class));
        doReturn(true).when(mMockNativeInterface).disconnectA2dp(any(BluetoothDevice.class));

        // Prepare and connect all test devices
        for (int i = 0; i < MAX_CONNECTED_AUDIO_DEVICES; i++) {
            BluetoothDevice testDevice = getTestDevice(i);
            testDevices[i] = testDevice;
            doReturn(CONNECTION_POLICY_ALLOWED)
                    .when(mAdapterService)
                    .getProfileConnectionPolicy(testDevice, BluetoothProfile.A2DP);
            // Send a connect request
            assertThat(mA2dpService.connect(testDevice)).isTrue();
            dispatchAtLeastOneMessage();
            // Verify the connection state broadcast, and that we are in Connecting state
            verifyConnectionStateIntent(testDevice, STATE_CONNECTING, STATE_DISCONNECTED);
            assertThat(mA2dpService.getConnectionState(testDevice)).isEqualTo(STATE_CONNECTING);
            // Send a message to trigger connection completed
            mA2dpService.onConnectionStateChangedFromNative(testDevice, STATE_CONNECTED, 0);
            dispatchAtLeastOneMessage();
            // Verify the connection state broadcast, and that we are in Connected state
            verifyConnectionStateIntent(testDevice, STATE_CONNECTED, STATE_CONNECTING);
            assertThat(mA2dpService.getConnectionState(testDevice)).isEqualTo(STATE_CONNECTED);
            // Verify the list of connected devices
            assertThat(mA2dpService.getConnectedDevices()).contains(testDevice);
        }

        // Prepare and connect the extra test device. The connect request should fail
        extraTestDevice = getTestDevice(MAX_CONNECTED_AUDIO_DEVICES);
        doReturn(CONNECTION_POLICY_ALLOWED)
                .when(mAdapterService)
                .getProfileConnectionPolicy(extraTestDevice, BluetoothProfile.A2DP);
        // Send a connect request
        assertThat(mA2dpService.connect(extraTestDevice)).isFalse();
    }

    /**
     * Test that only CONNECTION_STATE_CONNECTED or CONNECTION_STATE_CONNECTING A2DP stack events
     * will create a state machine.
     */
    @Test
    public void testCreateStateMachineStackEvents() {
        // Update the device priority so okToConnect() returns true
        doReturn(CONNECTION_POLICY_ALLOWED)
                .when(mAdapterService)
                .getProfileConnectionPolicy(mDevice, BluetoothProfile.A2DP);
        doReturn(true).when(mMockNativeInterface).connectA2dp(any(BluetoothDevice.class));
        doReturn(true).when(mMockNativeInterface).disconnectA2dp(any(BluetoothDevice.class));

        // A2DP stack event: CONNECTION_STATE_CONNECTING - state machine should be created
        generateConnectionMessageFromNative(mDevice, STATE_CONNECTING, STATE_DISCONNECTED);
        assertThat(mA2dpService.getConnectionState(mDevice)).isEqualTo(STATE_CONNECTING);
        assertThat(mA2dpService.getDevices()).contains(mDevice);

        // A2DP stack event: CONNECTION_STATE_DISCONNECTED - state machine should be removed
        generateConnectionMessageFromNative(mDevice, STATE_DISCONNECTED, STATE_CONNECTING);
        assertThat(mA2dpService.getConnectionState(mDevice)).isEqualTo(STATE_DISCONNECTED);
        assertThat(mA2dpService.getDevices()).contains(mDevice);

        mA2dpService.bondStateChanged(
                mDevice, BluetoothDevice.BOND_NONE, BluetoothDevice.TRANSPORT_BREDR);
        dispatchAtLeastOneMessage();
        assertThat(mA2dpService.getDevices()).doesNotContain(mDevice);

        // A2DP stack event: CONNECTION_STATE_CONNECTED - state machine should be created
        generateConnectionMessageFromNative(mDevice, STATE_CONNECTED, STATE_DISCONNECTED);
        assertThat(mA2dpService.getConnectionState(mDevice)).isEqualTo(STATE_CONNECTED);
        assertThat(mA2dpService.getDevices()).contains(mDevice);

        // A2DP stack event: EVENT_TYPE_AUDIO_STATE_CHANGED - Intent broadcast should be generated
        // NOTE: The first message (STATE_PLAYING -> STATE_NOT_PLAYING) is generated internally
        // by the state machine when Connected, and needs to be extracted first before generating
        // the actual message from native.
        verifyIntentSent(
                hasAction(BluetoothA2dp.ACTION_PLAYING_STATE_CHANGED),
                hasExtra(BluetoothDevice.EXTRA_DEVICE, mDevice),
                hasExtra(BluetoothProfile.EXTRA_STATE, BluetoothA2dp.STATE_NOT_PLAYING),
                hasExtra(BluetoothProfile.EXTRA_PREVIOUS_STATE, BluetoothA2dp.STATE_PLAYING));

        // A2DP stack event: CONNECTION_STATE_DISCONNECTED - state machine should be removed
        generateConnectionMessageFromNative(mDevice, STATE_DISCONNECTED, STATE_CONNECTED);
        assertThat(mA2dpService.getConnectionState(mDevice)).isEqualTo(STATE_DISCONNECTED);
        assertThat(mA2dpService.getDevices()).contains(mDevice);

        mA2dpService.bondStateChanged(
                mDevice, BluetoothDevice.BOND_NONE, BluetoothDevice.TRANSPORT_BREDR);
        dispatchAtLeastOneMessage();
        assertThat(mA2dpService.getDevices()).doesNotContain(mDevice);

        // A2DP stack event: CONNECTION_STATE_DISCONNECTING - state machine should not be created
        generateUnexpectedConnectionMessageFromNative(mDevice, STATE_DISCONNECTING);
        assertThat(mA2dpService.getConnectionState(mDevice)).isEqualTo(STATE_DISCONNECTED);
        assertThat(mA2dpService.getDevices()).doesNotContain(mDevice);

        // A2DP stack event: CONNECTION_STATE_DISCONNECTED - state machine should not be created
        generateUnexpectedConnectionMessageFromNative(mDevice, STATE_DISCONNECTED);
        assertThat(mA2dpService.getConnectionState(mDevice)).isEqualTo(STATE_DISCONNECTED);
        assertThat(mA2dpService.getDevices()).doesNotContain(mDevice);
    }

    /**
     * Test that EVENT_TYPE_AUDIO_STATE_CHANGED and EVENT_TYPE_CODEC_CONFIG_CHANGED events are
     * processed.
     */
    @Test
    public void testProcessAudioStateChangedCodecConfigChangedEvents() {
        BluetoothCodecConfig codecConfigSbc =
                buildBluetoothCodecConfig(
                        BluetoothCodecConfig.SOURCE_CODEC_TYPE_SBC,
                        BluetoothCodecConfig.CODEC_PRIORITY_DEFAULT,
                        BluetoothCodecConfig.SAMPLE_RATE_44100,
                        BluetoothCodecConfig.BITS_PER_SAMPLE_16,
                        BluetoothCodecConfig.CHANNEL_MODE_STEREO,
                        0,
                        0,
                        0,
                        0); // Codec-specific fields
        BluetoothCodecConfig codecConfig = codecConfigSbc;
        BluetoothCodecConfig[] codecsLocalCapabilities = new BluetoothCodecConfig[1];
        BluetoothCodecConfig[] codecsSelectableCapabilities = new BluetoothCodecConfig[1];
        codecsLocalCapabilities[0] = codecConfigSbc;
        codecsSelectableCapabilities[0] = codecConfigSbc;
        BluetoothCodecStatus codecStatus =
                new BluetoothCodecStatus(
                        codecConfig,
                        Arrays.asList(codecsLocalCapabilities),
                        Arrays.asList(codecsSelectableCapabilities));

        // Update the device priority so okToConnect() returns true
        doReturn(CONNECTION_POLICY_ALLOWED)
                .when(mAdapterService)
                .getProfileConnectionPolicy(mDevice, BluetoothProfile.A2DP);
        doReturn(true).when(mMockNativeInterface).connectA2dp(any(BluetoothDevice.class));
        doReturn(true).when(mMockNativeInterface).disconnectA2dp(any(BluetoothDevice.class));

        // A2DP stack event: EVENT_TYPE_AUDIO_STATE_CHANGED - state machine should not be created
        generateUnexpectedAudioMessageFromNative(mDevice, A2dpNativeCallback.AUDIO_STATE_STARTED);
        assertThat(mA2dpService.getConnectionState(mDevice)).isEqualTo(STATE_DISCONNECTED);
        assertThat(mA2dpService.getDevices()).doesNotContain(mDevice);

        // A2DP stack event: EVENT_TYPE_CODEC_CONFIG_CHANGED - state machine should not be created
        generateUnexpectedCodecMessageFromNative(mDevice, codecStatus);
        assertThat(mA2dpService.getConnectionState(mDevice)).isEqualTo(STATE_DISCONNECTED);
        assertThat(mA2dpService.getDevices()).doesNotContain(mDevice);

        // A2DP stack event: CONNECTION_STATE_CONNECTED - state machine should be created
        generateConnectionMessageFromNative(mDevice, STATE_CONNECTED, STATE_DISCONNECTED);
        assertThat(mA2dpService.getConnectionState(mDevice)).isEqualTo(STATE_CONNECTED);
        assertThat(mA2dpService.getDevices()).contains(mDevice);

        // A2DP stack event: EVENT_TYPE_AUDIO_STATE_CHANGED - Intent broadcast should be generated
        // NOTE: The first message (STATE_PLAYING -> STATE_NOT_PLAYING) is generated internally
        // by the state machine when Connected, and needs to be extracted first before generating
        // the actual message from native.
        verifyIntentSent(
                hasAction(BluetoothA2dp.ACTION_PLAYING_STATE_CHANGED),
                hasExtra(BluetoothDevice.EXTRA_DEVICE, mDevice),
                hasExtra(BluetoothProfile.EXTRA_STATE, BluetoothA2dp.STATE_NOT_PLAYING),
                hasExtra(BluetoothProfile.EXTRA_PREVIOUS_STATE, BluetoothA2dp.STATE_PLAYING));

        generateAudioMessageFromNative(
                mDevice,
                A2dpNativeCallback.AUDIO_STATE_STARTED,
                BluetoothA2dp.STATE_PLAYING,
                BluetoothA2dp.STATE_NOT_PLAYING);
        assertThat(mA2dpService.getConnectionState(mDevice)).isEqualTo(STATE_CONNECTED);
        assertThat(mA2dpService.getDevices()).contains(mDevice);

        // A2DP stack event: EVENT_TYPE_CODEC_CONFIG_CHANGED - Intent broadcast should be generated
        generateCodecMessageFromNative(mDevice, codecStatus);
        assertThat(mA2dpService.getConnectionState(mDevice)).isEqualTo(STATE_CONNECTED);
        assertThat(mA2dpService.getDevices()).contains(mDevice);

        // A2DP stack event: CONNECTION_STATE_DISCONNECTED - state machine should be removed
        generateConnectionMessageFromNative(mDevice, STATE_DISCONNECTED, STATE_CONNECTED);
        assertThat(mA2dpService.getConnectionState(mDevice)).isEqualTo(STATE_DISCONNECTED);
        assertThat(mA2dpService.getDevices()).contains(mDevice);
        mA2dpService.bondStateChanged(
                mDevice, BluetoothDevice.BOND_NONE, BluetoothDevice.TRANSPORT_BREDR);
        dispatchAtLeastOneMessage();
        assertThat(mA2dpService.getDevices()).doesNotContain(mDevice);
    }

    /** Test that a state machine is removed after the device is unbond. */
    @Test
    public void testDeleteStateMachineUnbondEvents() {
        // Update the device priority so okToConnect() returns true
        doReturn(CONNECTION_POLICY_ALLOWED)
                .when(mAdapterService)
                .getProfileConnectionPolicy(mDevice, BluetoothProfile.A2DP);
        doReturn(true).when(mMockNativeInterface).connectA2dp(any(BluetoothDevice.class));
        doReturn(true).when(mMockNativeInterface).disconnectA2dp(any(BluetoothDevice.class));

        // A2DP stack event: CONNECTION_STATE_CONNECTING - state machine should be created
        generateConnectionMessageFromNative(mDevice, STATE_CONNECTING, STATE_DISCONNECTED);
        assertThat(mA2dpService.getConnectionState(mDevice)).isEqualTo(STATE_CONNECTING);
        assertThat(mA2dpService.getDevices()).contains(mDevice);
        // Device unbond - state machine is not removed
        mA2dpService.bondStateChanged(
                mDevice, BluetoothDevice.BOND_NONE, BluetoothDevice.TRANSPORT_BREDR);
        // Verify that the intent CONNECTION_STATE_CHANGED is generated
        // for the existing connections.
        verifyConnectionStateIntent(mDevice, STATE_DISCONNECTED, STATE_CONNECTING);
        assertThat(mA2dpService.getDevices()).doesNotContain(mDevice);

        // A2DP stack event: CONNECTION_STATE_CONNECTED - state machine is not removed
        mA2dpService.bondStateChanged(
                mDevice, BluetoothDevice.BOND_BONDED, BluetoothDevice.TRANSPORT_BREDR);
        generateConnectionMessageFromNative(mDevice, STATE_CONNECTING, STATE_DISCONNECTED);
        generateConnectionMessageFromNative(mDevice, STATE_CONNECTED, STATE_CONNECTING);
        assertThat(mA2dpService.getConnectionState(mDevice)).isEqualTo(STATE_CONNECTED);
        assertThat(mA2dpService.getDevices()).contains(mDevice);
        // Device unbond - state machine is not removed
        mA2dpService.bondStateChanged(
                mDevice, BluetoothDevice.BOND_NONE, BluetoothDevice.TRANSPORT_BREDR);
        // Verify that the intent CONNECTION_STATE_CHANGED is generated
        // for the existing connections.
        verifyConnectionStateIntent(mDevice, STATE_DISCONNECTED, STATE_CONNECTED);
        assertThat(mA2dpService.getDevices()).doesNotContain(mDevice);

        // A2DP stack event: CONNECTION_STATE_DISCONNECTING - state machine is not removed
        mA2dpService.bondStateChanged(
                mDevice, BluetoothDevice.BOND_BONDED, BluetoothDevice.TRANSPORT_BREDR);
        generateConnectionMessageFromNative(mDevice, STATE_CONNECTING, STATE_DISCONNECTED);
        generateConnectionMessageFromNative(mDevice, STATE_CONNECTED, STATE_CONNECTING);
        generateConnectionMessageFromNative(mDevice, STATE_DISCONNECTING, STATE_CONNECTED);
        assertThat(mA2dpService.getConnectionState(mDevice)).isEqualTo(STATE_DISCONNECTING);
        assertThat(mA2dpService.getDevices()).contains(mDevice);
        // Device unbond - state machine is not removed
        mA2dpService.bondStateChanged(
                mDevice, BluetoothDevice.BOND_NONE, BluetoothDevice.TRANSPORT_BREDR);
        // Verify that the intent CONNECTION_STATE_CHANGED is generated
        // for the existing connections.
        verifyConnectionStateIntent(mDevice, STATE_DISCONNECTED, STATE_DISCONNECTING);
        assertThat(mA2dpService.getDevices()).doesNotContain(mDevice);

        // A2DP stack event: CONNECTION_STATE_DISCONNECTED - state machine is not removed
        mA2dpService.bondStateChanged(
                mDevice, BluetoothDevice.BOND_BONDED, BluetoothDevice.TRANSPORT_BREDR);
        generateConnectionMessageFromNative(mDevice, STATE_CONNECTING, STATE_DISCONNECTED);
        generateConnectionMessageFromNative(mDevice, STATE_CONNECTED, STATE_CONNECTING);
        generateConnectionMessageFromNative(mDevice, STATE_DISCONNECTING, STATE_CONNECTED);
        generateConnectionMessageFromNative(mDevice, STATE_DISCONNECTED, STATE_DISCONNECTING);
        assertThat(mA2dpService.getConnectionState(mDevice)).isEqualTo(STATE_DISCONNECTED);
        assertThat(mA2dpService.getDevices()).contains(mDevice);
        // Device unbond - state machine is removed
        mA2dpService.bondStateChanged(
                mDevice, BluetoothDevice.BOND_NONE, BluetoothDevice.TRANSPORT_BREDR);
        dispatchAtLeastOneMessage();
        assertThat(mA2dpService.getDevices()).doesNotContain(mDevice);
    }

    /**
     * Test that a CONNECTION_STATE_DISCONNECTED A2DP stack event will remove the state machine only
     * if the device is unbond.
     */
    @Test
    public void testDeleteStateMachineDisconnectEvents() {
        // Update the device priority so okToConnect() returns true
        doReturn(CONNECTION_POLICY_ALLOWED)
                .when(mAdapterService)
                .getProfileConnectionPolicy(mDevice, BluetoothProfile.A2DP);
        doReturn(true).when(mMockNativeInterface).connectA2dp(any(BluetoothDevice.class));
        doReturn(true).when(mMockNativeInterface).disconnectA2dp(any(BluetoothDevice.class));

        // A2DP stack event: CONNECTION_STATE_CONNECTING - state machine should be created
        generateConnectionMessageFromNative(mDevice, STATE_CONNECTING, STATE_DISCONNECTED);
        assertThat(mA2dpService.getConnectionState(mDevice)).isEqualTo(STATE_CONNECTING);
        assertThat(mA2dpService.getDevices()).contains(mDevice);

        // A2DP stack event: CONNECTION_STATE_DISCONNECTED - state machine is not removed
        generateConnectionMessageFromNative(mDevice, STATE_DISCONNECTED, STATE_CONNECTING);
        assertThat(mA2dpService.getConnectionState(mDevice)).isEqualTo(STATE_DISCONNECTED);
        assertThat(mA2dpService.getDevices()).contains(mDevice);

        // A2DP stack event: CONNECTION_STATE_CONNECTING - state machine remains
        generateConnectionMessageFromNative(mDevice, STATE_CONNECTING, STATE_DISCONNECTED);
        assertThat(mA2dpService.getConnectionState(mDevice)).isEqualTo(STATE_CONNECTING);
        assertThat(mA2dpService.getDevices()).contains(mDevice);

        // Device bond state marked as unbond - state machine is not removed
        doReturn(BluetoothDevice.BOND_NONE)
                .when(mAdapterService)
                .getBondState(any(BluetoothDevice.class));
        assertThat(mA2dpService.getDevices()).contains(mDevice);

        // A2DP stack event: CONNECTION_STATE_DISCONNECTED - state machine is removed
        generateConnectionMessageFromNative(mDevice, STATE_DISCONNECTED, STATE_CONNECTING);
        assertThat(mA2dpService.getConnectionState(mDevice)).isEqualTo(STATE_DISCONNECTED);
        assertThat(mA2dpService.getDevices()).doesNotContain(mDevice);
    }

    /** Test that whether active device been removed after enable silence mode */
    @Test
    public void testSetSilenceMode() {
        BluetoothDevice otherDevice = getTestDevice(237);
        connectDevice(mDevice);
        connectDevice(otherDevice);
        doReturn(true).when(mMockNativeInterface).setActiveDevice(any(BluetoothDevice.class));
        doReturn(true)
                .when(mMockNativeInterface)
                .setSilenceDevice(any(BluetoothDevice.class), anyBoolean());

        // Test whether active device been removed after enable silence mode.
        assertThat(mA2dpService.setActiveDevice(mDevice)).isTrue();
        assertThat(mA2dpService.getActiveDevice()).isEqualTo(mDevice);
        assertThat(mA2dpService.setSilenceMode(mDevice, true)).isTrue();
        verify(mMockNativeInterface).setSilenceDevice(mDevice, true);
        assertThat(mA2dpService.getActiveDevice()).isNull();

        // Test whether active device been resumed after disable silence mode.
        assertThat(mA2dpService.setSilenceMode(mDevice, false)).isTrue();
        verify(mMockNativeInterface).setSilenceDevice(mDevice, false);
        assertThat(mA2dpService.getActiveDevice()).isEqualTo(mDevice);

        // Test that active device should not be changed when silence a non-active device
        assertThat(mA2dpService.setActiveDevice(mDevice)).isTrue();
        assertThat(mA2dpService.getActiveDevice()).isEqualTo(mDevice);
        assertThat(mA2dpService.setSilenceMode(otherDevice, true)).isTrue();
        verify(mMockNativeInterface).setSilenceDevice(otherDevice, true);
        assertThat(mA2dpService.getActiveDevice()).isEqualTo(mDevice);

        // Test that active device should not be changed when another device exits silence mode
        assertThat(mA2dpService.setSilenceMode(otherDevice, false)).isTrue();
        verify(mMockNativeInterface).setSilenceDevice(otherDevice, false);
        assertThat(mA2dpService.getActiveDevice()).isEqualTo(mDevice);
    }

    @Test
    public void testSetActiveDevice_withNull_returnsFalse() {
        // Null is not accepted.
        assertThat(mA2dpService.setActiveDevice(null)).isFalse();
    }

    /**
     * Test whether removeActiveDevice(false) suppresses noisy intent. Music should keep playing.
     * (e.g. user selected LE headset via UI)
     */
    @Test
    public void testRemoveActiveDevice_whenStopAudioIsFalse_suppressNoisyIntent() {
        connectDevice(mDevice);
        doReturn(true).when(mMockNativeInterface).setActiveDevice(any(BluetoothDevice.class));
        assertThat(mA2dpService.setActiveDevice(mDevice)).isTrue();
        assertThat(mA2dpService.getActiveDevice()).isEqualTo(mDevice);

        assertThat(mA2dpService.disconnect(mDevice)).isTrue();
        dispatchAtLeastOneMessage();

        verifyConnectionStateIntent(mDevice, STATE_DISCONNECTING, STATE_CONNECTED);
        mA2dpService.removeActiveDevice(false);

        verify(mAvrcpTargetService).handleA2dpActiveDeviceChanged(isNull());
        ArgumentCaptor<BluetoothProfileConnectionInfo> connectionInfoArgumentCaptor =
                ArgumentCaptor.forClass(BluetoothProfileConnectionInfo.class);
        verify(mAudioManager)
                .handleBluetoothActiveDeviceChanged(
                        isNull(), eq(mDevice), connectionInfoArgumentCaptor.capture());
        BluetoothProfileConnectionInfo connectionInfo = connectionInfoArgumentCaptor.getValue();
        // Should suppress noisy intent. (i.e. Music should keep playing)
        assertThat(connectionInfo.isSuppressNoisyIntent()).isTrue();
    }

    /**
     * Test whether removeActiveDevice(true) does not suppress noisy intent. Music should pause.
     * (e.g. The solely connected BT device is disconnected)
     */
    @Test
    public void testRemoveActiveDevice_whenStopAudioIsFalse_doesNotSuppressNoisyIntent() {
        connectDevice(mDevice);
        doReturn(true).when(mMockNativeInterface).setActiveDevice(any(BluetoothDevice.class));
        assertThat(mA2dpService.setActiveDevice(mDevice)).isTrue();
        assertThat(mA2dpService.getActiveDevice()).isEqualTo(mDevice);

        assertThat(mA2dpService.disconnect(mDevice)).isTrue();
        dispatchAtLeastOneMessage();

        verifyConnectionStateIntent(mDevice, STATE_DISCONNECTING, STATE_CONNECTED);
        mA2dpService.removeActiveDevice(true);

        verify(mAvrcpTargetService).handleA2dpActiveDeviceChanged(isNull());
        ArgumentCaptor<BluetoothProfileConnectionInfo> connectionInfoArgumentCaptor =
                ArgumentCaptor.forClass(BluetoothProfileConnectionInfo.class);
        verify(mAudioManager)
                .handleBluetoothActiveDeviceChanged(
                        isNull(), eq(mDevice), connectionInfoArgumentCaptor.capture());
        BluetoothProfileConnectionInfo connectionInfo = connectionInfoArgumentCaptor.getValue();
        // Should not suppress noisy intent. (i.e. Music should pause)
        assertThat(connectionInfo.isSuppressNoisyIntent()).isFalse();
    }

    /**
     * Test that whether updateOptionalCodecsSupport() method is working as intended when a
     * Bluetooth device is connected with A2DP.
     */
    @Test
    public void testUpdateOptionalCodecsSupport() {
        mExpectedEnableStorageCalls = 0;
        mExpectedDisableStorageCalls = 0;
        int verifySupportTime = 0;
        int verifyNotSupportTime = 0;
        // Test for device supports optional codec
        testUpdateOptionalCodecsSupportCase(
                BluetoothA2dp.OPTIONAL_CODECS_SUPPORT_UNKNOWN,
                true,
                BluetoothA2dp.OPTIONAL_CODECS_PREF_UNKNOWN,
                ++verifySupportTime,
                verifyNotSupportTime);
        testUpdateOptionalCodecsSupportCase(
                BluetoothA2dp.OPTIONAL_CODECS_SUPPORT_UNKNOWN,
                true,
                BluetoothA2dp.OPTIONAL_CODECS_PREF_ENABLED,
                ++verifySupportTime,
                verifyNotSupportTime);
        testUpdateOptionalCodecsSupportCase(
                BluetoothA2dp.OPTIONAL_CODECS_SUPPORT_UNKNOWN,
                true,
                BluetoothA2dp.OPTIONAL_CODECS_PREF_DISABLED,
                ++verifySupportTime,
                verifyNotSupportTime);
        testUpdateOptionalCodecsSupportCase(
                BluetoothA2dp.OPTIONAL_CODECS_SUPPORTED,
                true,
                BluetoothA2dp.OPTIONAL_CODECS_PREF_UNKNOWN,
                verifySupportTime,
                verifyNotSupportTime);
        testUpdateOptionalCodecsSupportCase(
                BluetoothA2dp.OPTIONAL_CODECS_SUPPORTED,
                true,
                BluetoothA2dp.OPTIONAL_CODECS_PREF_ENABLED,
                verifySupportTime,
                verifyNotSupportTime);
        testUpdateOptionalCodecsSupportCase(
                BluetoothA2dp.OPTIONAL_CODECS_SUPPORTED,
                true,
                BluetoothA2dp.OPTIONAL_CODECS_PREF_DISABLED,
                verifySupportTime,
                verifyNotSupportTime);
        testUpdateOptionalCodecsSupportCase(
                BluetoothA2dp.OPTIONAL_CODECS_NOT_SUPPORTED,
                true,
                BluetoothA2dp.OPTIONAL_CODECS_PREF_UNKNOWN,
                ++verifySupportTime,
                verifyNotSupportTime);
        testUpdateOptionalCodecsSupportCase(
                BluetoothA2dp.OPTIONAL_CODECS_NOT_SUPPORTED,
                true,
                BluetoothA2dp.OPTIONAL_CODECS_PREF_ENABLED,
                ++verifySupportTime,
                verifyNotSupportTime);
        testUpdateOptionalCodecsSupportCase(
                BluetoothA2dp.OPTIONAL_CODECS_NOT_SUPPORTED,
                true,
                BluetoothA2dp.OPTIONAL_CODECS_PREF_DISABLED,
                ++verifySupportTime,
                verifyNotSupportTime);

        // Test for device not supports optional codec
        testUpdateOptionalCodecsSupportCase(
                BluetoothA2dp.OPTIONAL_CODECS_SUPPORT_UNKNOWN,
                false,
                BluetoothA2dp.OPTIONAL_CODECS_PREF_UNKNOWN,
                verifySupportTime,
                ++verifyNotSupportTime);
        testUpdateOptionalCodecsSupportCase(
                BluetoothA2dp.OPTIONAL_CODECS_SUPPORT_UNKNOWN,
                false,
                BluetoothA2dp.OPTIONAL_CODECS_PREF_ENABLED,
                verifySupportTime,
                ++verifyNotSupportTime);
        testUpdateOptionalCodecsSupportCase(
                BluetoothA2dp.OPTIONAL_CODECS_SUPPORT_UNKNOWN,
                false,
                BluetoothA2dp.OPTIONAL_CODECS_PREF_DISABLED,
                verifySupportTime,
                ++verifyNotSupportTime);
        testUpdateOptionalCodecsSupportCase(
                BluetoothA2dp.OPTIONAL_CODECS_SUPPORTED,
                false,
                BluetoothA2dp.OPTIONAL_CODECS_PREF_UNKNOWN,
                verifySupportTime,
                ++verifyNotSupportTime);
        testUpdateOptionalCodecsSupportCase(
                BluetoothA2dp.OPTIONAL_CODECS_SUPPORTED,
                false,
                BluetoothA2dp.OPTIONAL_CODECS_PREF_ENABLED,
                verifySupportTime,
                ++verifyNotSupportTime);
        testUpdateOptionalCodecsSupportCase(
                BluetoothA2dp.OPTIONAL_CODECS_SUPPORTED,
                false,
                BluetoothA2dp.OPTIONAL_CODECS_PREF_DISABLED,
                verifySupportTime,
                ++verifyNotSupportTime);
        testUpdateOptionalCodecsSupportCase(
                BluetoothA2dp.OPTIONAL_CODECS_NOT_SUPPORTED,
                false,
                BluetoothA2dp.OPTIONAL_CODECS_PREF_UNKNOWN,
                verifySupportTime,
                verifyNotSupportTime);
        testUpdateOptionalCodecsSupportCase(
                BluetoothA2dp.OPTIONAL_CODECS_NOT_SUPPORTED,
                false,
                BluetoothA2dp.OPTIONAL_CODECS_PREF_ENABLED,
                verifySupportTime,
                verifyNotSupportTime);
        testUpdateOptionalCodecsSupportCase(
                BluetoothA2dp.OPTIONAL_CODECS_NOT_SUPPORTED,
                false,
                BluetoothA2dp.OPTIONAL_CODECS_PREF_DISABLED,
                verifySupportTime,
                verifyNotSupportTime);
    }

    /**
     * Tests that {@link A2dpService#sendPreferredAudioProfileChangeToAudioFramework()} sends
     * requests to the audio framework when there is an active A2DP device.
     */
    @Test
    public void testSendPreferredAudioProfileChangeToAudioFramework() {
        doReturn(true).when(mMockNativeInterface).setActiveDevice(any(BluetoothDevice.class));
        assertThat(mA2dpService.removeActiveDevice(true)).isTrue();
        assertThat(mA2dpService.getActiveDevice()).isNull();

        // Send 0 requests when the active device is null
        assertThat(mA2dpService.sendPreferredAudioProfileChangeToAudioFramework()).isEqualTo(0);

        // Send 1 request when there is an A2DP active device
        connectDevice(mDevice);
        assertThat(mA2dpService.setActiveDevice(mDevice)).isTrue();
        assertThat(mA2dpService.getActiveDevice()).isEqualTo(mDevice);
        assertThat(mA2dpService.sendPreferredAudioProfileChangeToAudioFramework()).isEqualTo(1);
    }

    @Test
    public void testDumpDoesNotCrash() {
        mA2dpService.dump(new StringBuilder());
    }

    private void connectDevice(BluetoothDevice device) {
        connectDeviceWithCodecStatus(device, null);
    }

    @Test
    public void testActiveDevice() {
        connectDevice(mDevice);

        /* Trigger setting active device */
        doReturn(true).when(mMockNativeInterface).setActiveDevice(any(BluetoothDevice.class));
        assertThat(mA2dpService.setActiveDevice(mDevice)).isTrue();

        /* Check if setting active devices sets right device */
        assertThat(mA2dpService.getActiveDevice()).isEqualTo(mDevice);

        /* Since A2dpService called AudioManager - assume Audio manager calls properly callback
         * mAudioManager.onAudioDeviceAdded
         */
        mA2dpService.updateAndBroadcastActiveDevice(mDevice);

        verifyIntentSent(
                hasAction(BluetoothA2dp.ACTION_ACTIVE_DEVICE_CHANGED),
                hasExtra(BluetoothDevice.EXTRA_DEVICE, mDevice));
        verify(mAvrcpTargetService).handleA2dpActiveDeviceChanged(mDevice);
    }

    @Test
    public void testStoredCodecWaitsForA2dpOutput() {
        connectDeviceWithStoredAacAndNoOutput();
        verifyAacRequested(never());

        reportA2dpOutputAdded(getTestDevice(6));
        verifyAacRequested(never());

        reportA2dpOutputAdded(mDevice);
        reportA2dpOutputAdded(mDevice);
        verifyAacRequested(times(1));
    }

    @Test
    public void testStoredCodecAppliedAtOnceWithA2dpOutput() {
        setA2dpOutput(mDevice);
        connectDeviceWithStoredAac();
        verifyAacRequested(times(1));
    }

    @Test
    public void testDeferredStoredCodecDroppedAfterDisconnect() {
        connectDeviceWithStoredAacAndNoOutput();
        generateConnectionMessageFromNative(mDevice, STATE_DISCONNECTED, STATE_CONNECTED);

        reportA2dpOutputAdded(mDevice);
        verifyAacRequested(never());
    }

    private void connectDeviceWithStoredAacAndNoOutput() {
        doReturn(new AudioDeviceInfo[0])
                .when(mAudioManager)
                .getDevices(AudioManager.GET_DEVICES_OUTPUTS);
        connectDeviceWithStoredAac();
    }

    private void connectDeviceWithStoredAac() {
        // The optional codecs request must not select AAC by itself
        doReturn(BluetoothA2dp.OPTIONAL_CODECS_PREF_DISABLED)
                .when(mStorage)
                .getA2dpOptionalCodecsEnabled(mDevice);
        doReturn(BluetoothCodecType.CODEC_ID_AAC).when(mStorage).getA2dpCodecIdPreference(mDevice);
        BluetoothCodecConfig sbc = codecConfig(BluetoothCodecConfig.SOURCE_CODEC_TYPE_SBC);
        BluetoothCodecConfig aac = codecConfig(BluetoothCodecConfig.SOURCE_CODEC_TYPE_AAC);
        List<BluetoothCodecConfig> capabilities = List.of(sbc, aac);
        connectDeviceWithCodecStatus(
                mDevice, new BluetoothCodecStatus(sbc, capabilities, capabilities));
    }

    private static BluetoothCodecConfig codecConfig(int codecType) {
        return buildBluetoothCodecConfig(
                codecType,
                BluetoothCodecConfig.CODEC_PRIORITY_DEFAULT,
                BluetoothCodecConfig.SAMPLE_RATE_44100,
                BluetoothCodecConfig.BITS_PER_SAMPLE_16,
                BluetoothCodecConfig.CHANNEL_MODE_STEREO,
                0,
                0,
                0,
                0);
    }

    private void verifyAacRequested(VerificationMode mode) {
        verify(mMockNativeInterface, mode)
                .setCodecConfigPreference(
                        eq(mDevice),
                        argThat(
                                configs ->
                                        configs[0].getExtendedCodecType().getCodecId()
                                                == BluetoothCodecType.CODEC_ID_AAC));
    }

    private void setA2dpOutput(BluetoothDevice device) {
        doReturn(AudioDeviceInfo.TYPE_BLUETOOTH_A2DP).when(mA2dpOutput).getType();
        doReturn(true).when(mA2dpOutput).isSink();
        doReturn(device.getAddress()).when(mA2dpOutput).getAddress();
        doReturn(new AudioDeviceInfo[] {mA2dpOutput})
                .when(mAudioManager)
                .getDevices(AudioManager.GET_DEVICES_OUTPUTS);
    }

    private void reportA2dpOutputAdded(BluetoothDevice device) {
        setA2dpOutput(device);
        dispatchA2dpOutputAdded(new AudioDeviceInfo[] {mA2dpOutput});
    }

    @Test
    public void testUnsupportedSscRatePreservesStoredCodecReplayAndPreferences() {
        connectDeviceWithStoredAacAndNoOutput();
        BluetoothCodecConfig sbc = codecConfig(BluetoothCodecConfig.SOURCE_CODEC_TYPE_SBC);
        BluetoothCodecConfig aac = codecConfig(BluetoothCodecConfig.SOURCE_CODEC_TYPE_AAC);
        List<BluetoothCodecConfig> capabilities = List.of(sbc, aac, sscCapability(false));
        reportCodecStatus(new BluetoothCodecStatus(sbc, capabilities, capabilities));
        assertThat(mA2dpService.getDeferredCodecReplayCount(mDevice)).isEqualTo(1);

        mA2dpService.setCodecConfigPreference(
                mDevice,
                sscRequest(
                        BluetoothCodecConfig.SAMPLE_RATE_96000,
                        BluetoothCodecConfig.BITS_PER_SAMPLE_32,
                        SSC_UHQ_ON));

        verify(mStorage, never()).setA2dpCodecIdPreference(any(), anyLong());
        assertThat(getSscUhqPreferences().contains(mDevice.getAddress())).isFalse();
        verifyAacRequested(never());
        reportA2dpOutputAdded(mDevice);
        verifyAacRequested(times(1));
    }

    @Test
    public void testManualSscRequiresMandatoryCodec() {
        BluetoothCodecConfig capability = sscCapability(true);
        connectDeviceWithCodecStatus(mDevice, sbcStatus(capability));
        List<BluetoothCodecConfig> capabilities = List.of(capability);
        reportCodecStatus(
                new BluetoothCodecStatus(
                        sscStatus(capability, 48000, 24, SSC_UHQ_OFF).getCodecConfig(),
                        capabilities,
                        capabilities));
        takeAllNativeRequests();

        mA2dpService.setCodecConfigPreference(
                mDevice,
                sscRequest(
                        BluetoothCodecConfig.SAMPLE_RATE_96000,
                        BluetoothCodecConfig.BITS_PER_SAMPLE_32,
                        SSC_UHQ_ON));

        verify(mStorage, never()).setA2dpCodecIdPreference(any(), anyLong());
        assertThat(getSscUhqPreferences().contains(mDevice.getAddress())).isFalse();
        assertThat(takeAllNativeRequests()).isEmpty();
    }

    @Test
    public void testSscUhqPreferenceTurnsOnForUhqRequest() {
        connectDeviceWithCodecStatus(mDevice, sbcStatus(sscCapability(true)));
        assertThat(mA2dpService.getSscUhqPreference(mDevice)).isFalse();

        mA2dpService.setCodecConfigPreference(
                mDevice,
                sscRequest(
                        BluetoothCodecConfig.SAMPLE_RATE_NONE,
                        BluetoothCodecConfig.BITS_PER_SAMPLE_NONE,
                        SSC_UHQ_ON));
        assertThat(mA2dpService.getSscUhqPreference(mDevice)).isTrue();

        setSscUhqPreference(false);
        mA2dpService.setCodecConfigPreference(
                mDevice,
                sscRequest(
                        BluetoothCodecConfig.SAMPLE_RATE_96000,
                        BluetoothCodecConfig.BITS_PER_SAMPLE_32,
                        SSC_UHQ_ON));
        assertThat(mA2dpService.getSscUhqPreference(mDevice)).isTrue();

        setSscUhqPreference(false);
        mA2dpService.setCodecConfigPreference(
                mDevice,
                sscRequest(
                        BluetoothCodecConfig.SAMPLE_RATE_96000,
                        BluetoothCodecConfig.BITS_PER_SAMPLE_32,
                        0));
        assertThat(mA2dpService.getSscUhqPreference(mDevice)).isTrue();
    }

    @Test
    public void testSscUhqPreferenceTurnsOffForDefaultRequest() {
        connectDeviceWithCodecStatus(mDevice, sbcStatus(sscCapability(true)));

        setSscUhqPreference(true);
        mA2dpService.setCodecConfigPreference(
                mDevice,
                sscRequest(
                        BluetoothCodecConfig.SAMPLE_RATE_NONE,
                        BluetoothCodecConfig.BITS_PER_SAMPLE_NONE,
                        SSC_UHQ_OFF));
        assertThat(mA2dpService.getSscUhqPreference(mDevice)).isFalse();

        setSscUhqPreference(true);
        mA2dpService.setCodecConfigPreference(
                mDevice,
                sscRequest(
                        BluetoothCodecConfig.SAMPLE_RATE_96000,
                        BluetoothCodecConfig.BITS_PER_SAMPLE_32,
                        SSC_UHQ_OFF));
        assertThat(mA2dpService.getSscUhqPreference(mDevice)).isFalse();

        setSscUhqPreference(true);
        mA2dpService.setCodecConfigPreference(
                mDevice,
                sscRequest(
                        BluetoothCodecConfig.SAMPLE_RATE_48000,
                        BluetoothCodecConfig.BITS_PER_SAMPLE_24,
                        0));
        assertThat(mA2dpService.getSscUhqPreference(mDevice)).isFalse();

        setSscUhqPreference(true);
        mA2dpService.setCodecConfigPreference(
                mDevice,
                sscRequest(
                        BluetoothCodecConfig.SAMPLE_RATE_44100,
                        BluetoothCodecConfig.BITS_PER_SAMPLE_16,
                        0));
        assertThat(mA2dpService.getSscUhqPreference(mDevice)).isFalse();
    }

    @Test
    public void testSscUhqPreferenceUnchangedWithoutHint() {
        connectDeviceWithCodecStatus(mDevice, sbcStatus(sscCapability(true)));
        BluetoothCodecConfig noHint =
                sscRequest(
                        BluetoothCodecConfig.SAMPLE_RATE_NONE,
                        BluetoothCodecConfig.BITS_PER_SAMPLE_NONE,
                        0);

        mA2dpService.setCodecConfigPreference(mDevice, noHint);
        assertThat(getSscUhqPreferences().contains(mDevice.getAddress())).isFalse();

        setSscUhqPreference(true);
        mA2dpService.setCodecConfigPreference(mDevice, noHint);
        assertThat(mA2dpService.getSscUhqPreference(mDevice)).isTrue();

        setSscUhqPreference(false);
        mA2dpService.setCodecConfigPreference(mDevice, noHint);
        assertThat(mA2dpService.getSscUhqPreference(mDevice)).isFalse();
    }

    @Test
    public void testNonSscRequestKeepsSscUhqPreference() {
        connectDeviceWithCodecStatus(mDevice, sbcStatus(sscCapability(true)));

        // A UHQ-looking SBC request does not turn the preference on
        setSscUhqPreference(false);
        mA2dpService.setCodecConfigPreference(
                mDevice,
                buildBluetoothCodecConfig(
                        BluetoothCodecConfig.SOURCE_CODEC_TYPE_SBC,
                        BluetoothCodecConfig.CODEC_PRIORITY_HIGHEST,
                        BluetoothCodecConfig.SAMPLE_RATE_96000,
                        BluetoothCodecConfig.BITS_PER_SAMPLE_32,
                        BluetoothCodecConfig.CHANNEL_MODE_STEREO,
                        SSC_UHQ_ON,
                        0,
                        0,
                        0));
        assertThat(mA2dpService.getSscUhqPreference(mDevice)).isFalse();

        // A default-looking SBC request does not turn the preference off
        setSscUhqPreference(true);
        mA2dpService.setCodecConfigPreference(
                mDevice,
                buildBluetoothCodecConfig(
                        BluetoothCodecConfig.SOURCE_CODEC_TYPE_SBC,
                        BluetoothCodecConfig.CODEC_PRIORITY_HIGHEST,
                        BluetoothCodecConfig.SAMPLE_RATE_44100,
                        BluetoothCodecConfig.BITS_PER_SAMPLE_16,
                        BluetoothCodecConfig.CHANNEL_MODE_STEREO,
                        SSC_UHQ_OFF,
                        0,
                        0,
                        0));
        assertThat(mA2dpService.getSscUhqPreference(mDevice)).isTrue();
    }

    @Test
    public void testSscUhqReplayWaitsForA2dpOutput() {
        setSscUhqPreference(true);
        connectActiveSscDeviceWithoutOutput();
        reportCodecStatus(sscStatus(sscCapability(true), 48000, 24, SSC_UHQ_OFF));
        assertThat(takeAllNativeRequests()).isEmpty();

        doReturn(getTestDevice(6).getAddress()).when(mA2dpOutput).getAddress();
        reportA2dpOutputAdded();
        assertThat(takeAllNativeRequests()).isEmpty();

        doReturn(mDevice.getAddress()).when(mA2dpOutput).getAddress();
        reportA2dpOutputAdded();
        reportA2dpOutputAdded();

        List<BluetoothCodecConfig> requests = takeAllNativeRequests();
        assertThat(requests).hasSize(1);
        assertThat(requests.get(0).getExtendedCodecType().getCodecId())
                .isEqualTo(BluetoothCodecType.CODEC_ID_SSC);
        assertThat(requests.get(0).getCodecSpecific1()).isEqualTo(SSC_UHQ_ON);
    }

    @Test
    public void testCodecIdReplayWaitsForA2dpOutput() {
        doReturn(BluetoothCodecType.CODEC_ID_AAC)
                .when(mStorage)
                .getA2dpCodecIdPreference(mDevice);
        connectActiveSscDeviceWithoutOutput();
        assertThat(takeAllNativeRequests()).isEmpty();

        doReturn(getTestDevice(6).getAddress()).when(mA2dpOutput).getAddress();
        reportA2dpOutputAdded();
        assertThat(takeAllNativeRequests()).isEmpty();

        doReturn(mDevice.getAddress()).when(mA2dpOutput).getAddress();
        reportA2dpOutputAdded();
        reportA2dpOutputAdded();

        List<BluetoothCodecConfig> requests = takeAllNativeRequests();
        assertThat(requests).hasSize(1);
        assertThat(requests.get(0).getExtendedCodecType().getCodecId())
                .isEqualTo(BluetoothCodecType.CODEC_ID_AAC);
    }

    @Test
    public void testDisablingOptionalCodecsClearsOptionalCodecChoice() {
        doReturn(BluetoothCodecType.CODEC_ID_AAC).when(mStorage).getA2dpCodecIdPreference(mDevice);

        mA2dpService.setOptionalCodecsEnabled(mDevice, BluetoothA2dp.OPTIONAL_CODECS_PREF_DISABLED);

        verify(mStorage)
                .setA2dpCodecIdPreference(mDevice, BluetoothStorageManager.CODEC_ID_PREFERENCE_NONE);
    }

    @Test
    public void testEnablingOptionalCodecsClearsSbcChoice() {
        doReturn(BluetoothCodecType.CODEC_ID_SBC).when(mStorage).getA2dpCodecIdPreference(mDevice);

        mA2dpService.setOptionalCodecsEnabled(mDevice, BluetoothA2dp.OPTIONAL_CODECS_PREF_ENABLED);

        verify(mStorage)
                .setA2dpCodecIdPreference(mDevice, BluetoothStorageManager.CODEC_ID_PREFERENCE_NONE);
    }

    @Test
    public void testOptionalCodecsKeepMatchingCodecChoice() {
        doReturn(BluetoothCodecType.CODEC_ID_SBC).when(mStorage).getA2dpCodecIdPreference(mDevice);
        mA2dpService.setOptionalCodecsEnabled(mDevice, BluetoothA2dp.OPTIONAL_CODECS_PREF_DISABLED);

        doReturn(BluetoothCodecType.CODEC_ID_AAC).when(mStorage).getA2dpCodecIdPreference(mDevice);
        mA2dpService.setOptionalCodecsEnabled(mDevice, BluetoothA2dp.OPTIONAL_CODECS_PREF_ENABLED);

        verify(mStorage, times(0)).setA2dpCodecIdPreference(any(), anyLong());
    }

    @Test
    public void testDisablingOptionalCodecsInvalidatesDeferredChoice() {
        doReturn(BluetoothCodecType.CODEC_ID_AAC).when(mStorage).getA2dpCodecIdPreference(mDevice);
        setSscUhqPreference(true);
        connectActiveSscDeviceWithoutOutput();
        assertThat(mA2dpService.getDeferredCodecReplayCount(mDevice)).isEqualTo(1);

        mA2dpService.setOptionalCodecsEnabled(mDevice, BluetoothA2dp.OPTIONAL_CODECS_PREF_DISABLED);

        assertThat(mA2dpService.getDeferredCodecReplayCount(mDevice)).isEqualTo(0);
    }

    @Test
    public void testDisablingOptionalCodecsDropsDeferredUhqWithoutCodecChoice() {
        setSscUhqPreference(true);
        connectActiveSscDeviceWithoutOutput();
        assertThat(mA2dpService.getDeferredCodecReplayCount(mDevice)).isEqualTo(1);

        mA2dpService.setOptionalCodecsEnabled(mDevice, BluetoothA2dp.OPTIONAL_CODECS_PREF_DISABLED);

        assertThat(mA2dpService.getDeferredCodecReplayCount(mDevice)).isEqualTo(0);
        reportA2dpOutputAdded();
        assertThat(takeSscUhqRequests()).isEmpty();
        assertThat(mA2dpService.getSscUhqPreference(mDevice)).isTrue();
    }

    @Test
    public void testDisabledOptionalCodecsBlockStaleSscUhqReplay() {
        doReturn(BluetoothA2dp.OPTIONAL_CODECS_PREF_DISABLED)
                .when(mStorage)
                .getA2dpOptionalCodecsEnabled(mDevice);
        connectActiveSscDeviceWithoutOutput();
        setSscUhqPreference(true);
        BluetoothCodecStatus status = sscStatus(sscCapability(true), 48000, 24, SSC_UHQ_OFF);

        reportCodecStatus(status);
        assertThat(mA2dpService.getDeferredCodecReplayCount(mDevice)).isEqualTo(0);
        reportA2dpOutputAdded();
        reportCodecStatus(status);

        assertThat(takeSscUhqRequests()).isEmpty();
        assertThat(mA2dpService.getSscUhqPreference(mDevice)).isTrue();
    }

    @Test
    public void testNonSscCodecIdReplayTakesPriorityOverSscUhq() {
        doReturn(BluetoothCodecType.CODEC_ID_AAC)
                .when(mStorage)
                .getA2dpCodecIdPreference(mDevice);
        setSscUhqPreference(true);
        connectActiveSscDeviceWithoutOutput();
        assertThat(takeAllNativeRequests()).isEmpty();
        assertThat(mA2dpService.getDeferredCodecReplayCount(mDevice)).isEqualTo(1);

        reportA2dpOutputAdded();

        List<BluetoothCodecConfig> requests = takeAllNativeRequests();
        assertThat(requests).hasSize(1);
        assertThat(requests.get(0).getExtendedCodecType().getCodecId())
                .isEqualTo(BluetoothCodecType.CODEC_ID_AAC);
    }

    @Test
    public void testDeferredCodecReplaysDroppedAfterDisconnect() {
        setSscUhqPreference(true);
        connectActiveSscDeviceWithoutOutput();
        // Defer UHQ first, then defer the stored codec-ID replay on the same link.
        doReturn(BluetoothCodecType.CODEC_ID_AAC)
                .when(mStorage)
                .getA2dpCodecIdPreference(mDevice);
        mA2dpService.updateOptionalCodecsSupport(mDevice);
        assertThat(takeAllNativeRequests()).isEmpty();
        assertThat(mA2dpService.getDeferredCodecReplayCount(mDevice)).isEqualTo(2);

        generateConnectionMessageFromNative(mDevice, STATE_DISCONNECTED, STATE_CONNECTED);
        assertThat(mA2dpService.getDeferredCodecReplayCount(mDevice)).isEqualTo(0);
        // Reconnect without requesting a new codec-ID replay or reporting a new codec status.
        doReturn((long) BluetoothStorageManager.CODEC_ID_PREFERENCE_NONE)
                .when(mStorage)
                .getA2dpCodecIdPreference(mDevice);
        connectDevice(mDevice);
        doReturn(BluetoothCodecType.CODEC_ID_AAC)
                .when(mStorage)
                .getA2dpCodecIdPreference(mDevice);
        reportA2dpOutputAdded();

        assertThat(takeAllNativeRequests()).isEmpty();
    }

    @Test
    public void testA2dpOutputAddedDuringQueryResumesSscUhqReplay() {
        connectActiveSscDeviceWithoutOutput();
        setSscUhqPreference(true);
        List<Runnable> queued = new ArrayList<>();
        mA2dpService.setSscUhqExecutor(queued::add);
        reportCodecStatus(sscStatus(sscCapability(true), 48000, 24, SSC_UHQ_OFF));
        assertThat(queued).hasSize(1);

        AudioDeviceInfo[] outputs = {mA2dpOutput};
        doAnswer(
                        invocation -> {
                            dispatchA2dpOutputAdded(outputs);
                            return null;
                        })
                .doReturn(outputs)
                .when(mAudioManager)
                .getDevices(AudioManager.GET_DEVICES_OUTPUTS);

        queued.remove(0).run();
        assertThat(takeAllNativeRequests()).isEmpty();
        assertThat(mA2dpService.getDeferredCodecReplayCount(mDevice)).isEqualTo(1);
        assertThat(queued).hasSize(1);

        queued.remove(0).run();
        List<BluetoothCodecConfig> requests = takeAllNativeRequests();
        assertThat(requests).hasSize(1);
        assertThat(requests.get(0).getCodecSpecific1()).isEqualTo(SSC_UHQ_ON);
    }

    private void connectActiveSscDeviceWithoutOutput() {
        doReturn(new AudioDeviceInfo[0])
                .when(mAudioManager)
                .getDevices(AudioManager.GET_DEVICES_OUTPUTS);
        BluetoothCodecConfig ssc =
                sscRequest(
                        BluetoothCodecConfig.SAMPLE_RATE_48000,
                        BluetoothCodecConfig.BITS_PER_SAMPLE_24,
                        SSC_UHQ_OFF);
        BluetoothCodecConfig aac =
                new BluetoothCodecConfig.Builder()
                        .setCodecType(BluetoothCodecConfig.SOURCE_CODEC_TYPE_AAC)
                        .setSampleRate(BluetoothCodecConfig.SAMPLE_RATE_48000)
                        .setBitsPerSample(BluetoothCodecConfig.BITS_PER_SAMPLE_16)
                        .setChannelMode(BluetoothCodecConfig.CHANNEL_MODE_STEREO)
                        .build();
        List<BluetoothCodecConfig> capabilities =
                List.of(sbcCapability(), aac, sscCapability(true));
        connectDeviceWithCodecStatus(
                mDevice, new BluetoothCodecStatus(ssc, capabilities, capabilities));
        doReturn(true).when(mMockNativeInterface).setActiveDevice(mDevice);
        assertThat(mA2dpService.setActiveDevice(mDevice)).isTrue();
    }

    private void reportA2dpOutputAdded() {
        AudioDeviceInfo[] outputs = {mA2dpOutput};
        doReturn(outputs).when(mAudioManager).getDevices(AudioManager.GET_DEVICES_OUTPUTS);
        dispatchA2dpOutputAdded(outputs);
    }

    private void dispatchA2dpOutputAdded(AudioDeviceInfo[] outputs) {
        ArgumentCaptor<AudioDeviceCallback> callbacks =
                ArgumentCaptor.forClass(AudioDeviceCallback.class);
        ArgumentCaptor<Handler> handlers = ArgumentCaptor.forClass(Handler.class);
        verify(mAudioManager, atLeast(1))
                .registerAudioDeviceCallback(callbacks.capture(), handlers.capture());
        // The replay callback is registered last with either active-device handling flag.
        AudioDeviceCallback replayCallback = callbacks.getValue();
        handlers.getValue().post(() -> replayCallback.onAudioDevicesAdded(outputs));
        dispatchAtLeastOneMessage();
    }

    @Test
    public void testSscUhqRequestedOnFirstSscUpdate() {
        connectDeviceWithCodecStatus(mDevice, sbcStatus(sscCapability(true)));
        setSscUhqPreference(true);
        takeSscUhqRequests();

        reportCodecStatus(sscStatus(sscCapability(true), 48000, 24, SSC_UHQ_OFF));

        List<BluetoothCodecConfig> requests = takeSscUhqRequests();
        assertThat(requests).hasSize(1);
        BluetoothCodecConfig request = requests.get(0);
        assertThat(request.getSampleRate()).isEqualTo(BluetoothCodecConfig.SAMPLE_RATE_96000);
        assertThat(request.getBitsPerSample()).isEqualTo(BluetoothCodecConfig.BITS_PER_SAMPLE_32);
        assertThat(request.getCodecSpecific1()).isEqualTo(SSC_UHQ_ON);
    }

    @Test
    public void testSscUhqRequestedOnReconnectWithIdenticalSscConfig() {
        BluetoothCodecStatus status = sscStatus(sscCapability(true), 48000, 24, SSC_UHQ_OFF);
        connectDeviceWithCodecStatus(mDevice, sbcStatus(sscCapability(true)));
        setSscUhqPreference(true);
        takeSscUhqRequests();

        // Use up every attempt of the first connection
        for (int i = 0; i < A2dpService.SSC_UHQ_MAX_ATTEMPTS; i++) {
            reportCodecStatus(status);
        }
        assertThat(takeSscUhqRequests()).hasSize(A2dpService.SSC_UHQ_MAX_ATTEMPTS);
        reportCodecStatus(status);
        assertThat(takeSscUhqRequests()).isEmpty();

        generateConnectionMessageFromNative(mDevice, STATE_DISCONNECTED, STATE_CONNECTED);
        // The same SSC config is reported while connecting: the request is made when the device
        // reaches CONNECTED, not at the next codec event
        generateConnectionMessageFromNative(mDevice, STATE_CONNECTING, STATE_DISCONNECTED);
        // Offload suppresses the broadcast when the audio parameters are unchanged.
        reportCodecStatus(status);
        assertThat(takeSscUhqRequests()).isEmpty();
        generateConnectionMessageFromNative(mDevice, STATE_CONNECTED, STATE_CONNECTING);
        assertThat(takeSscUhqRequests()).hasSize(1);

        // Another report of it asks again, the count started over at the disconnect
        reportCodecStatus(status);
        assertThat(takeSscUhqRequests()).hasSize(1);
    }

    @Test
    public void testSscUhqNotRequestedAtConnectedFromPreviousLinkStatus() {
        setSscUhqPreference(true);
        connectDeviceWithCodecStatus(
                mDevice, sscStatus(sscCapability(true), 48000, 24, SSC_UHQ_OFF));
        assertThat(takeSscUhqRequests()).hasSize(1);
        generateConnectionMessageFromNative(mDevice, STATE_DISCONNECTED, STATE_CONNECTED);

        // The state machine still holds the SSC status of the previous link, but this link has
        // not reported one yet
        connectDevice(mDevice);

        assertThat(takeSscUhqRequests()).isEmpty();
    }

    @Test
    public void testSscUhqRequestedAgainWhileCurrentStaysNotUhq() {
        connectDeviceWithCodecStatus(mDevice, sbcStatus(sscCapability(true)));
        setSscUhqPreference(true);
        takeSscUhqRequests();

        BluetoothCodecStatus status = sscStatus(sscCapability(true), 48000, 24, SSC_UHQ_OFF);
        for (int i = 0; i < A2dpService.SSC_UHQ_MAX_ATTEMPTS; i++) {
            reportCodecStatus(status);
            assertThat(takeSscUhqRequests()).hasSize(1);
        }

        // The attempts are used up
        reportCodecStatus(status);
        assertThat(takeSscUhqRequests()).isEmpty();
        reportCodecStatus(sscStatus(sscCapability(true), 44100, 16, SSC_UHQ_OFF));
        assertThat(takeSscUhqRequests()).isEmpty();
    }

    @Test
    public void testSscUhqNotRequestedWhenAlreadyActive() {
        connectDeviceWithCodecStatus(mDevice, sbcStatus(sscCapability(true)));
        setSscUhqPreference(true);
        takeSscUhqRequests();

        reportCodecStatus(sscStatus(sscCapability(true), 96000, 32, SSC_UHQ_ON));

        assertThat(takeSscUhqRequests()).isEmpty();
    }

    @Test
    public void testSscUhqNotRequestedWithout96kCapability() {
        connectDeviceWithCodecStatus(mDevice, sbcStatus(sscCapability(false)));
        setSscUhqPreference(true);
        takeSscUhqRequests();

        reportCodecStatus(sscStatus(sscCapability(false), 48000, 24, SSC_UHQ_OFF));

        assertThat(takeSscUhqRequests()).isEmpty();
    }

    @Test
    public void testSscUhqNotRequestedWhenPreferenceOff() {
        setSscUhqPreference(false);
        connectDeviceWithCodecStatus(mDevice, sbcStatus(sscCapability(true)));
        takeSscUhqRequests();

        reportCodecStatus(sscStatus(sscCapability(true), 48000, 24, SSC_UHQ_OFF));

        assertThat(takeSscUhqRequests()).isEmpty();
    }

    @Test
    public void testSscUhqNotRequestedWhenNotConnected() {
        setSscUhqPreference(true);

        // A device without a connection reports an SSC status
        mA2dpService.sscCodecStatusUpdated(
                mDevice, sscStatus(sscCapability(true), 48000, 24, SSC_UHQ_OFF));

        assertThat(takeSscUhqRequests()).isEmpty();
    }

    @Test
    public void testSscUhqRequestedWhenStatusArrivedWhileConnecting() {
        setSscUhqPreference(true);

        // The SSC status arrives while the device is still connecting: no request until CONNECTED
        connectDeviceWithCodecStatus(
                mDevice, sscStatus(sscCapability(true), 48000, 24, SSC_UHQ_OFF));

        assertThat(takeSscUhqRequests()).hasSize(1);
    }

    @Test
    public void testSscUhqAttemptNotCountedWhenRequestNeverReachesNative() {
        connectDeviceWithCodecStatus(mDevice, sbcStatus(sscCapability(true)));
        setSscUhqPreference(true);
        takeSscUhqRequests();

        // Without the mandatory codec among the selectable ones the request is dropped
        BluetoothCodecConfig sscCapability = sscCapability(true);
        BluetoothCodecStatus withoutMandatory =
                new BluetoothCodecStatus(
                        sscRequest(
                                BluetoothCodecConfig.SAMPLE_RATE_48000,
                                BluetoothCodecConfig.BITS_PER_SAMPLE_24,
                                SSC_UHQ_OFF),
                        Arrays.asList(sscCapability),
                        Arrays.asList(sscCapability));
        for (int i = 0; i <= A2dpService.SSC_UHQ_MAX_ATTEMPTS; i++) {
            reportCodecStatus(withoutMandatory);
        }
        assertThat(takeSscUhqRequests()).isEmpty();

        // Every attempt is still available once the request can go out
        BluetoothCodecStatus status = sscStatus(sscCapability(true), 48000, 24, SSC_UHQ_OFF);
        for (int i = 0; i < A2dpService.SSC_UHQ_MAX_ATTEMPTS; i++) {
            reportCodecStatus(status);
        }
        assertThat(takeSscUhqRequests()).hasSize(A2dpService.SSC_UHQ_MAX_ATTEMPTS);
    }

    @Test
    public void testSscUhqRequestRunsOnItsExecutor() {
        connectDeviceWithCodecStatus(mDevice, sbcStatus(sscCapability(true)));
        setSscUhqPreference(true);
        takeSscUhqRequests();
        List<Runnable> queued = new ArrayList<>();
        mA2dpService.setSscUhqExecutor(queued::add);

        reportCodecStatus(sscStatus(sscCapability(true), 48000, 24, SSC_UHQ_OFF));

        // The state machine only queued the request
        assertThat(queued).hasSize(1);
        assertThat(takeSscUhqRequests()).isEmpty();
        queued.get(0).run();
        assertThat(takeSscUhqRequests()).hasSize(1);
    }

    @Test
    public void testSscUhqQueuedRequestDroppedAfterUserTurnsItOff() {
        connectDeviceWithCodecStatus(mDevice, sbcStatus(sscCapability(true)));
        setSscUhqPreference(true);
        takeSscUhqRequests();
        List<Runnable> queued = new ArrayList<>();
        mA2dpService.setSscUhqExecutor(queued::add);

        reportCodecStatus(sscStatus(sscCapability(true), 48000, 24, SSC_UHQ_OFF));
        assertThat(queued).hasSize(1);

        // The user turns UHQ off before the queued request runs
        mA2dpService.setCodecConfigPreference(
                mDevice,
                sscRequest(
                        BluetoothCodecConfig.SAMPLE_RATE_48000,
                        BluetoothCodecConfig.BITS_PER_SAMPLE_24,
                        SSC_UHQ_OFF));
        assertThat(mA2dpService.getSscUhqPreference(mDevice)).isFalse();
        assertThat(queued).hasSize(2);
        queued.forEach(Runnable::run);

        assertThat(takeSscUhqRequests()).isEmpty();
        assertThat(mA2dpService.getSscUhqPreference(mDevice)).isFalse();
    }

    @Test
    public void testManualOffDuringAutomaticOnIsSentLast() {
        connectDeviceWithCodecStatus(mDevice, sbcStatus(sscCapability(true)));
        takeAllNativeRequests();
        setSscUhqPreference(true);
        List<Runnable> queued = new ArrayList<>();
        mA2dpService.setSscUhqExecutor(queued::add);
        BluetoothCodecConfig off =
                sscRequest(
                        BluetoothCodecConfig.SAMPLE_RATE_48000,
                        BluetoothCodecConfig.BITS_PER_SAMPLE_24,
                        SSC_UHQ_OFF);
        // Native has accepted ON but the cached status still says OFF.
        doAnswer(
                        invocation -> {
                            mA2dpService.setCodecConfigPreference(mDevice, off);
                            return true;
                        })
                .doReturn(true)
                .when(mMockNativeInterface)
                .setCodecConfigPreference(
                        eq(mDevice),
                        argThat(configs -> configs.length == 1 && configs[0] != null));

        reportCodecStatus(sscStatus(sscCapability(true), 48000, 24, SSC_UHQ_OFF));
        assertThat(queued).hasSize(1);
        queued.remove(0).run();
        assertThat(queued).hasSize(1);
        assertThat(getSscUhqPreferences().contains(mDevice.getAddress())).isTrue();
        assertThat(mA2dpService.getSscUhqPreference(mDevice)).isFalse();
        queued.remove(0).run();

        List<BluetoothCodecConfig> sent = takeAllNativeRequests();
        assertThat(sent).hasSize(2);
        assertThat(sent.get(0).getCodecSpecific1()).isEqualTo(SSC_UHQ_ON);
        assertThat(sent.get(1)).isEqualTo(off);
    }

    @Test
    public void testManualSbcMatchingCachedStatusOverridesPendingAutomaticUhq() {
        BluetoothCodecStatus sbc = sbcStatus(sscCapability(true));
        connectDeviceWithCodecStatus(mDevice, sbc);
        takeAllNativeRequests();
        setSscUhqPreference(true);
        reportCodecStatus(sscStatus(sscCapability(true), 48000, 24, SSC_UHQ_OFF));
        assertThat(takeSscUhqRequests()).hasSize(1);

        // An SBC report arrives before native confirms the automatic UHQ request.
        reportCodecStatus(sbc);
        takeAllNativeRequests();
        mA2dpService.setCodecConfigPreference(mDevice, sbc.getCodecConfig());

        assertThat(takeAllNativeRequests()).containsExactly(sbc.getCodecConfig());
        assertThat(mA2dpService.getSscUhqPreference(mDevice)).isTrue();
    }

    @Test
    public void testManualOffReplacesDeferredAutomaticOn() {
        setSscUhqPreference(true);
        connectActiveSscDeviceWithoutOutput();
        assertThat(mA2dpService.getDeferredCodecReplayCount(mDevice)).isEqualTo(1);
        BluetoothCodecConfig off =
                sscRequest(
                        BluetoothCodecConfig.SAMPLE_RATE_NONE,
                        BluetoothCodecConfig.BITS_PER_SAMPLE_NONE,
                        SSC_UHQ_OFF);
        mA2dpService.setCodecConfigPreference(mDevice, off);
        assertThat(takeAllNativeRequests()).isEmpty();

        doReturn(false).when(mA2dpOutput).isSink();
        reportA2dpOutputAdded();
        assertThat(takeAllNativeRequests()).isEmpty();
        reportA2dpOutputAdded(mDevice);
        reportA2dpOutputAdded(mDevice);
        assertThat(takeAllNativeRequests()).containsExactly(off);
    }

    @Test
    public void testUnbondRemovesOnlyThisDevicesChoiceAndCancelsReplay() {
        setSscUhqPreference(true);
        String other = getTestDevice(6).getAddress();
        getSscUhqPreferences().edit().putBoolean(other, false).apply();
        connectActiveSscDeviceWithoutOutput();
        assertThat(mA2dpService.getDeferredCodecReplayCount(mDevice)).isEqualTo(1);

        mA2dpService.bondStateChanged(
                mDevice, BluetoothDevice.BOND_NONE, BluetoothDevice.TRANSPORT_BREDR);
        dispatchAtLeastOneMessage();
        assertThat(getSscUhqPreferences().contains(mDevice.getAddress())).isFalse();
        assertThat(getSscUhqPreferences().contains(other)).isTrue();
        assertThat(getSscUhqPreferences().getBoolean(other, true)).isFalse();
        assertThat(mA2dpService.getDeferredCodecReplayCount(mDevice)).isEqualTo(0);
        reportA2dpOutputAdded(mDevice);
        assertThat(takeAllNativeRequests()).isEmpty();
    }

    @Test
    public void testSscUhqQueuedRequestRequiresBondAtExecution() {
        connectDeviceWithCodecStatus(mDevice, sbcStatus(sscCapability(true)));
        takeAllNativeRequests();
        setSscUhqPreference(true);
        List<Runnable> queued = new ArrayList<>();
        mA2dpService.setSscUhqExecutor(queued::add);
        reportCodecStatus(sscStatus(sscCapability(true), 48000, 24, SSC_UHQ_OFF));
        assertThat(queued).hasSize(1);
        doReturn(BluetoothDevice.BOND_NONE).when(mAdapterService).getBondState(mDevice);
        queued.remove(0).run();
        assertThat(takeAllNativeRequests()).isEmpty();
    }

    @Test
    public void testStoredCodecWaitsForFreshStatusAfterReconnect() {
        connectDeviceWithStoredAacAndNoOutput();
        BluetoothCodecStatus status = mA2dpService.getCodecStatus(mDevice);
        generateConnectionMessageFromNative(mDevice, STATE_DISCONNECTED, STATE_CONNECTED);

        connectDevice(mDevice);
        reportA2dpOutputAdded(mDevice);
        verifyAacRequested(never());
        reportCodecStatus(status);
        verifyAacRequested(times(1));
    }

    @Test
    public void testSscUhqRequestDoesNotChangeStoredPreference() {
        connectDeviceWithCodecStatus(mDevice, sbcStatus(sscCapability(true)));
        setSscUhqPreference(true);
        takeSscUhqRequests();

        BluetoothCodecStatus status = sscStatus(sscCapability(true), 48000, 24, SSC_UHQ_OFF);
        for (int i = 0; i < A2dpService.SSC_UHQ_MAX_ATTEMPTS; i++) {
            reportCodecStatus(status);
        }

        assertThat(takeSscUhqRequests()).hasSize(A2dpService.SSC_UHQ_MAX_ATTEMPTS);
        assertThat(mA2dpService.getSscUhqPreference(mDevice)).isTrue();
        verify(mStorage, times(0)).setA2dpCodecIdPreference(any(), anyLong());
    }

    @Test
    public void testUserSscRequestResetsSscUhqAttempts() {
        connectDeviceWithCodecStatus(mDevice, sbcStatus(sscCapability(true)));
        setSscUhqPreference(true);
        takeSscUhqRequests();

        BluetoothCodecStatus status = sscStatus(sscCapability(true), 48000, 24, SSC_UHQ_OFF);
        for (int i = 0; i < A2dpService.SSC_UHQ_MAX_ATTEMPTS; i++) {
            reportCodecStatus(status);
        }
        assertThat(takeSscUhqRequests()).hasSize(A2dpService.SSC_UHQ_MAX_ATTEMPTS);
        reportCodecStatus(status);
        assertThat(takeSscUhqRequests()).isEmpty();

        // A user request for SSC, here for UHQ again, starts the count over
        mA2dpService.setCodecConfigPreference(
                mDevice,
                sscRequest(
                        BluetoothCodecConfig.SAMPLE_RATE_96000,
                        BluetoothCodecConfig.BITS_PER_SAMPLE_32,
                        SSC_UHQ_ON));
        takeSscUhqRequests();
        reportCodecStatus(status);
        assertThat(takeSscUhqRequests()).hasSize(1);
    }

    @Test
    public void testSscUhqAttemptsResetByCodecSwitch() {
        connectDeviceWithCodecStatus(mDevice, sbcStatus(sscCapability(true)));
        setSscUhqPreference(true);
        takeSscUhqRequests();

        BluetoothCodecStatus status = sscStatus(sscCapability(true), 48000, 24, SSC_UHQ_OFF);
        for (int i = 0; i < A2dpService.SSC_UHQ_MAX_ATTEMPTS; i++) {
            reportCodecStatus(status);
        }
        assertThat(takeSscUhqRequests()).hasSize(A2dpService.SSC_UHQ_MAX_ATTEMPTS);

        reportCodecStatus(sbcStatus(sscCapability(true)));
        assertThat(takeSscUhqRequests()).isEmpty();

        reportCodecStatus(status);
        assertThat(takeSscUhqRequests()).hasSize(1);
    }

    @Test
    public void testSscUhqOffRequestedWhenUhqActiveAndChoiceOff() {
        connectDeviceWithCodecStatus(mDevice, sbcStatus(sscCapability(true)));
        setSscUhqPreference(false);
        takeAllNativeRequests();

        // The peer or an earlier automatic request left UHQ active against the stored choice
        reportCodecStatus(sscStatus(sscCapability(true), 96000, 32, SSC_UHQ_ON));

        List<BluetoothCodecConfig> requests = takeAllNativeRequests();
        assertThat(requests).hasSize(1);
        BluetoothCodecConfig request = requests.get(0);
        assertThat(request.getCodecPriority())
                .isEqualTo(BluetoothCodecConfig.CODEC_PRIORITY_HIGHEST);
        assertThat(request.getSampleRate()).isEqualTo(BluetoothCodecConfig.SAMPLE_RATE_NONE);
        assertThat(request.getBitsPerSample()).isEqualTo(BluetoothCodecConfig.BITS_PER_SAMPLE_NONE);
        assertThat(request.getChannelMode()).isEqualTo(BluetoothCodecConfig.CHANNEL_MODE_STEREO);
        assertThat(request.getCodecSpecific1()).isEqualTo(SSC_UHQ_OFF);
        assertThat(mA2dpService.getSscUhqPreference(mDevice)).isFalse();
    }

    @Test
    public void testSscUhqOffNotRequestedWithoutStoredChoice() {
        connectDeviceWithCodecStatus(mDevice, sbcStatus(sscCapability(true)));
        takeAllNativeRequests();

        // The peer chose UHQ and the user never made a choice: UHQ stays
        reportCodecStatus(sscStatus(sscCapability(true), 96000, 32, SSC_UHQ_ON));

        // Any request counts, neither an off nor an unexpected on
        assertThat(takeAllNativeRequests()).isEmpty();
    }

    @Test
    public void testSscUhqDisconnectClearsBeforeLaterCodecEvent() {
        setSscUhqPreference(true);
        connectDeviceWithCodecStatus(
                mDevice, sscStatus(sscCapability(true), 48000, 24, SSC_UHQ_OFF));
        assertThat(takeSscUhqRequests()).hasSize(1);

        // The state machine reports the disconnect and the next link's codec status in this order
        // before the looper runs the posted handlers
        mA2dpService.handleConnectionStateChanged(mDevice, STATE_CONNECTED, STATE_DISCONNECTED);
        mA2dpService.sscCodecStatusUpdated(
                mDevice, sscStatus(sscCapability(true), 48000, 24, SSC_UHQ_OFF));
        mA2dpService.handleConnectionStateChanged(mDevice, STATE_DISCONNECTED, STATE_CONNECTED);
        takeSscUhqRequests();
        dispatchAtLeastOneMessage();

        // The posted DISCONNECTED did not forget the codec status of the new link
        assertThat(takeSscUhqRequests()).hasSize(1);
    }

    @Test
    public void testSscUhqQueuedRequestDroppedWithoutNewLinkStatus() {
        connectDeviceWithCodecStatus(mDevice, sbcStatus(sscCapability(true)));
        setSscUhqPreference(true);
        takeSscUhqRequests();
        List<Runnable> queued = new ArrayList<>();
        mA2dpService.setSscUhqExecutor(queued::add);

        reportCodecStatus(sscStatus(sscCapability(true), 48000, 24, SSC_UHQ_OFF));
        assertThat(queued).hasSize(1);

        // The link ends and a new one connects before the task runs, without a codec event. The
        // state machine still holds the previous link's status.
        generateConnectionMessageFromNative(mDevice, STATE_DISCONNECTED, STATE_CONNECTED);
        connectDevice(mDevice);
        queued.get(0).run();

        assertThat(takeSscUhqRequests()).isEmpty();
    }

    @Test
    public void testSscUhqRequestDroppedAfterCleanup() {
        connectDeviceWithCodecStatus(mDevice, sbcStatus(sscCapability(true)));
        setSscUhqPreference(true);
        takeSscUhqRequests();
        List<Runnable> queued = new ArrayList<>();
        mA2dpService.setSscUhqExecutor(queued::add);

        reportCodecStatus(sscStatus(sscCapability(true), 48000, 24, SSC_UHQ_OFF));
        assertThat(queued).hasSize(1);

        // Only the stop: the link, the status and the attempts are all still valid
        mA2dpService.stopSscUhqRequests();
        queued.get(0).run();

        assertThat(takeAllNativeRequests()).isEmpty();
    }

    @Test
    public void testSscUhqTaskFromPreviousLinkDroppedAfterNewLinkStatus() {
        connectDeviceWithCodecStatus(mDevice, sbcStatus(sscCapability(true)));
        setSscUhqPreference(true);
        takeAllNativeRequests();
        List<Runnable> queued = new ArrayList<>();
        mA2dpService.setSscUhqExecutor(queued::add);
        BluetoothCodecStatus status = sscStatus(sscCapability(true), 48000, 24, SSC_UHQ_OFF);

        // Link A queues a task
        reportCodecStatus(status);
        assertThat(queued).hasSize(1);

        // Link A ends, link B connects and reports its own codec status, which queues its task
        generateConnectionMessageFromNative(mDevice, STATE_DISCONNECTED, STATE_CONNECTED);
        connectDevice(mDevice);
        reportCodecStatus(status);
        assertThat(queued).hasSize(2);

        // The task of link A sees the codec status of link B but does not belong to it
        queued.get(0).run();
        assertThat(takeAllNativeRequests()).isEmpty();

        // The task of link B is not charged for it
        queued.get(1).run();
        assertThat(takeAllNativeRequests()).hasSize(1);

        // One attempt is spent, the rest of the budget is left
        mA2dpService.setSscUhqExecutor(Runnable::run);
        for (int i = 0; i < A2dpService.SSC_UHQ_MAX_ATTEMPTS + 2; i++) {
            reportCodecStatus(status);
        }
        assertThat(takeAllNativeRequests()).hasSize(A2dpService.SSC_UHQ_MAX_ATTEMPTS - 1);
    }

    @Test
    public void testRejectedNonSscUserRequestDoesNotBlockSscUhq() {
        connectDeviceWithCodecStatus(mDevice, sbcStatus(sscCapability(true)));
        setSscUhqPreference(true);
        takeAllNativeRequests();

        // AAC is not selectable for this device, so the codec config rejects the request
        BluetoothCodecConfig aacRequest =
                buildBluetoothCodecConfig(
                        BluetoothCodecConfig.SOURCE_CODEC_TYPE_AAC,
                        BluetoothCodecConfig.CODEC_PRIORITY_HIGHEST,
                        BluetoothCodecConfig.SAMPLE_RATE_44100,
                        BluetoothCodecConfig.BITS_PER_SAMPLE_16,
                        BluetoothCodecConfig.CHANNEL_MODE_STEREO,
                        0,
                        0,
                        0,
                        0);
        mA2dpService.setCodecConfigPreference(mDevice, aacRequest);
        assertThat(takeAllNativeRequests()).isEmpty();

        reportCodecStatus(sscStatus(sscCapability(true), 48000, 24, SSC_UHQ_OFF));

        List<BluetoothCodecConfig> requests = takeAllNativeRequests();
        assertThat(requests).hasSize(1);
        assertThat(requests.get(0).getCodecSpecific1()).isEqualTo(SSC_UHQ_ON);
    }

    @Test
    public void testNonSscUserRequestBlocksQueuedSscUhq() {
        BluetoothCodecConfig aacCapability =
                buildBluetoothCodecConfig(
                        BluetoothCodecConfig.SOURCE_CODEC_TYPE_AAC,
                        BluetoothCodecConfig.CODEC_PRIORITY_DEFAULT,
                        BluetoothCodecConfig.SAMPLE_RATE_44100
                                | BluetoothCodecConfig.SAMPLE_RATE_48000,
                        BluetoothCodecConfig.BITS_PER_SAMPLE_16,
                        BluetoothCodecConfig.CHANNEL_MODE_STEREO,
                        0,
                        0,
                        0,
                        0);
        BluetoothCodecConfig sscCapability = sscCapability(true);
        List<BluetoothCodecConfig> capabilities =
                Arrays.asList(sbcCapability(), aacCapability, sscCapability);
        BluetoothCodecStatus status =
                new BluetoothCodecStatus(
                        sscRequest(
                                BluetoothCodecConfig.SAMPLE_RATE_48000,
                                BluetoothCodecConfig.BITS_PER_SAMPLE_24,
                                SSC_UHQ_OFF),
                        capabilities,
                        capabilities);
        connectDeviceWithCodecStatus(mDevice, sbcStatus(sscCapability));
        setSscUhqPreference(true);
        takeSscUhqRequests();
        List<Runnable> queued = new ArrayList<>();
        mA2dpService.setSscUhqExecutor(queued::add);

        reportCodecStatus(status);
        assertThat(queued).hasSize(1);

        // The user picks AAC while the automatic request waits
        BluetoothCodecConfig aacRequest =
                buildBluetoothCodecConfig(
                        BluetoothCodecConfig.SOURCE_CODEC_TYPE_AAC,
                        BluetoothCodecConfig.CODEC_PRIORITY_HIGHEST,
                        BluetoothCodecConfig.SAMPLE_RATE_44100,
                        BluetoothCodecConfig.BITS_PER_SAMPLE_16,
                        BluetoothCodecConfig.CHANNEL_MODE_STEREO,
                        0,
                        0,
                        0,
                        0);
        mA2dpService.setCodecConfigPreference(mDevice, aacRequest);
        assertThat(queued).hasSize(2);
        queued.forEach(Runnable::run);

        List<BluetoothCodecConfig> sent = takeAllNativeRequests();
        assertThat(sent).hasSize(1);
        assertThat(sent.get(0).getCodecType())
                .isEqualTo(BluetoothCodecConfig.SOURCE_CODEC_TYPE_AAC);
    }

    private SharedPreferences getSscUhqPreferences() {
        return mDeviceProtectedContext.getSharedPreferences(
                SSC_UHQ_PREFERENCE_FILE, Context.MODE_PRIVATE);
    }

    private void setSscUhqPreference(boolean enabled) {
        assertThat(
                        getSscUhqPreferences()
                                .edit()
                                .putBoolean(mDevice.getAddress(), enabled)
                                .commit())
                .isTrue();
    }

    private static BluetoothCodecType sscCodecType() {
        return new BluetoothCodecType(
                SSC_NATIVE_CODEC_TYPE,
                BluetoothCodecType.CODEC_ID_SSC,
                "SSC");
    }

    private static BluetoothCodecConfig sscRequest(
            int sampleRate, int bitsPerSample, long codecSpecific1) {
        return new BluetoothCodecConfig.Builder()
                .setExtendedCodecType(sscCodecType())
                .setCodecPriority(BluetoothCodecConfig.CODEC_PRIORITY_HIGHEST)
                .setSampleRate(sampleRate)
                .setBitsPerSample(bitsPerSample)
                .setChannelMode(BluetoothCodecConfig.CHANNEL_MODE_STEREO)
                .setCodecSpecific1(codecSpecific1)
                .build();
    }

    private static BluetoothCodecConfig sscCapability(boolean with96k) {
        int sampleRates =
                BluetoothCodecConfig.SAMPLE_RATE_44100 | BluetoothCodecConfig.SAMPLE_RATE_48000;
        int bits =
                BluetoothCodecConfig.BITS_PER_SAMPLE_16 | BluetoothCodecConfig.BITS_PER_SAMPLE_24;
        if (with96k) {
            sampleRates |= BluetoothCodecConfig.SAMPLE_RATE_96000;
            bits |= BluetoothCodecConfig.BITS_PER_SAMPLE_32;
        }
        return new BluetoothCodecConfig.Builder()
                .setExtendedCodecType(sscCodecType())
                .setCodecPriority(BluetoothCodecConfig.CODEC_PRIORITY_DEFAULT)
                .setSampleRate(sampleRates)
                .setBitsPerSample(bits)
                .setChannelMode(BluetoothCodecConfig.CHANNEL_MODE_STEREO)
                .build();
    }

    private static BluetoothCodecConfig sbcCapability() {
        return buildBluetoothCodecConfig(
                BluetoothCodecConfig.SOURCE_CODEC_TYPE_SBC,
                BluetoothCodecConfig.CODEC_PRIORITY_DEFAULT,
                BluetoothCodecConfig.SAMPLE_RATE_44100 | BluetoothCodecConfig.SAMPLE_RATE_48000,
                BluetoothCodecConfig.BITS_PER_SAMPLE_16,
                BluetoothCodecConfig.CHANNEL_MODE_STEREO | BluetoothCodecConfig.CHANNEL_MODE_MONO,
                0,
                0,
                0,
                0);
    }

    /** Codec status with SBC (the mandatory codec) as the current codec. */
    private static BluetoothCodecStatus sbcStatus(BluetoothCodecConfig sscCapability) {
        BluetoothCodecConfig current =
                buildBluetoothCodecConfig(
                        BluetoothCodecConfig.SOURCE_CODEC_TYPE_SBC,
                        BluetoothCodecConfig.CODEC_PRIORITY_HIGHEST,
                        BluetoothCodecConfig.SAMPLE_RATE_44100,
                        BluetoothCodecConfig.BITS_PER_SAMPLE_16,
                        BluetoothCodecConfig.CHANNEL_MODE_STEREO,
                        0,
                        0,
                        0,
                        0);
        List<BluetoothCodecConfig> capabilities = Arrays.asList(sbcCapability(), sscCapability);
        return new BluetoothCodecStatus(current, capabilities, capabilities);
    }

    /** Codec status with SSC as the current codec. */
    private static BluetoothCodecStatus sscStatus(
            BluetoothCodecConfig sscCapability, int rateHz, int bits, long codecSpecific1) {
        int sampleRate =
                switch (rateHz) {
                    case 44100 -> BluetoothCodecConfig.SAMPLE_RATE_44100;
                    case 48000 -> BluetoothCodecConfig.SAMPLE_RATE_48000;
                    default -> BluetoothCodecConfig.SAMPLE_RATE_96000;
                };
        int bitsPerSample =
                switch (bits) {
                    case 16 -> BluetoothCodecConfig.BITS_PER_SAMPLE_16;
                    case 24 -> BluetoothCodecConfig.BITS_PER_SAMPLE_24;
                    default -> BluetoothCodecConfig.BITS_PER_SAMPLE_32;
                };
        List<BluetoothCodecConfig> capabilities = Arrays.asList(sbcCapability(), sscCapability);
        return new BluetoothCodecStatus(
                sscRequest(sampleRate, bitsPerSample, codecSpecific1), capabilities, capabilities);
    }

    /** Delivers a codec status from native and runs the state machine. */
    private void reportCodecStatus(BluetoothCodecStatus codecStatus) {
        mA2dpService.onCodecConfigChangedFromNative(mDevice, codecStatus);
        dispatchAtLeastOneMessage();
    }

    /** Returns the SSC UHQ requests sent to native since the previous call, then forgets them. */
    private List<BluetoothCodecConfig> takeSscUhqRequests() {
        return takeSscRequests(SSC_UHQ_ON);
    }

    /**
     * Returns the SSC requests with the given codec specific 1 sent to native since the previous
     * call, then forgets every request.
     */
    private List<BluetoothCodecConfig> takeSscRequests(long codecSpecific1) {
        List<BluetoothCodecConfig> requests = new ArrayList<>();
        for (BluetoothCodecConfig config : takeAllNativeRequests()) {
            if (config.getExtendedCodecType() != null
                    && config.getExtendedCodecType().getCodecId() == BluetoothCodecType.CODEC_ID_SSC
                    && config.getCodecSpecific1() == codecSpecific1) {
                requests.add(config);
            }
        }
        return requests;
    }

    /** Returns every single-config request sent to native since the previous call, then forgets. */
    private List<BluetoothCodecConfig> takeAllNativeRequests() {
        ArgumentCaptor<BluetoothCodecConfig[]> captor =
                ArgumentCaptor.forClass(BluetoothCodecConfig[].class);
        verify(mMockNativeInterface, atLeast(0))
                .setCodecConfigPreference(eq(mDevice), captor.capture());
        List<BluetoothCodecConfig> requests = new ArrayList<>();
        for (BluetoothCodecConfig[] configs : captor.getAllValues()) {
            if (configs.length == 1) {
                requests.add(configs[0]);
            }
        }
        clearInvocations(mMockNativeInterface);
        return requests;
    }

    private void connectDeviceWithCodecStatus(
            BluetoothDevice device, BluetoothCodecStatus codecStatus) {
        List<BluetoothDevice> prevConnectedDevices = mA2dpService.getConnectedDevices();

        // Update the device priority so okToConnect() returns true
        doReturn(CONNECTION_POLICY_ALLOWED)
                .when(mAdapterService)
                .getProfileConnectionPolicy(device, BluetoothProfile.A2DP);
        doReturn(true).when(mMockNativeInterface).connectA2dp(device);
        doReturn(true).when(mMockNativeInterface).disconnectA2dp(device);
        doReturn(true)
                .when(mMockNativeInterface)
                .setCodecConfigPreference(
                        any(BluetoothDevice.class), any(BluetoothCodecConfig[].class));

        // Send a connect request
        assertThat(mA2dpService.connect(device)).isTrue();
        dispatchAtLeastOneMessage();

        // Verify the connection state broadcast, and that we are in Connecting state
        verifyConnectionStateIntent(device, STATE_CONNECTING, STATE_DISCONNECTED);
        assertThat(mA2dpService.getConnectionState(device)).isEqualTo(STATE_CONNECTING);

        if (codecStatus != null) {
            generateCodecMessageFromNative(device, codecStatus);
        }

        // Send a message to trigger connection completed
        mA2dpService.onConnectionStateChangedFromNative(device, STATE_CONNECTED, 0);
        dispatchAtLeastOneMessage();

        // Verify the connection state broadcast, and that we are in Connected state
        verifyConnectionStateIntent(device, STATE_CONNECTED, STATE_CONNECTING);
        assertThat(mA2dpService.getConnectionState(device)).isEqualTo(STATE_CONNECTED);

        // Verify that the device is in the list of connected devices
        assertThat(mA2dpService.getConnectedDevices()).contains(device);
        // Verify the list of previously connected devices
        for (BluetoothDevice prevDevice : prevConnectedDevices) {
            assertThat(mA2dpService.getConnectedDevices()).contains(prevDevice);
        }

        dispatchNoMessages();
    }

    private void generateConnectionMessageFromNative(
            BluetoothDevice device, int newConnectionState, int oldConnectionState) {
        mA2dpService.onConnectionStateChangedFromNative(device, newConnectionState, 0);
        dispatchAtLeastOneMessage();
        // Verify the connection state broadcast
        verifyConnectionStateIntent(device, newConnectionState, oldConnectionState);
        dispatchNoMessages();
    }

    private void generateUnexpectedConnectionMessageFromNative(
            BluetoothDevice device, int newConnectionState) {
        mA2dpService.onConnectionStateChangedFromNative(device, newConnectionState, 0);
        // Verify the connection state broadcast
        mInOrder.verify(mAdapterService, timeout(TIMEOUT.toMillis()).times(0))
                .sendBroadcast(any(), any(), any());
        dispatchNoMessages();
    }

    private void generateAudioMessageFromNative(
            BluetoothDevice device, int audioStackEvent, int newAudioState, int oldAudioState) {
        mA2dpService.onAudioStateChangedFromNative(device, audioStackEvent);
        dispatchAtLeastOneMessage();
        // Verify the audio state broadcast
        verifyIntentSent(
                hasAction(BluetoothA2dp.ACTION_PLAYING_STATE_CHANGED),
                hasExtra(BluetoothDevice.EXTRA_DEVICE, device),
                hasExtra(BluetoothProfile.EXTRA_STATE, newAudioState),
                hasExtra(BluetoothProfile.EXTRA_PREVIOUS_STATE, oldAudioState));
        dispatchNoMessages();
    }

    private void generateUnexpectedAudioMessageFromNative(
            BluetoothDevice device, int audioStackEvent) {
        mA2dpService.onAudioStateChangedFromNative(device, audioStackEvent);
        // Verify the audio state broadcast
        mInOrder.verify(mAdapterService, timeout(TIMEOUT.toMillis()).times(0))
                .sendBroadcast(any(), any(), any());
    }

    private void generateCodecMessageFromNative(
            BluetoothDevice device, BluetoothCodecStatus codecStatus) {
        mA2dpService.onCodecConfigChangedFromNative(device, codecStatus);
        dispatchAtLeastOneMessage();
        verifyIntentSent(
                hasAction(BluetoothA2dp.ACTION_CODEC_CONFIG_CHANGED),
                hasExtra(BluetoothDevice.EXTRA_DEVICE, device),
                hasExtra(BluetoothCodecStatus.EXTRA_CODEC_STATUS, codecStatus));
    }

    private void generateUnexpectedCodecMessageFromNative(
            BluetoothDevice device, BluetoothCodecStatus codecStatus) {
        mA2dpService.onCodecConfigChangedFromNative(device, codecStatus);
        // Verify the codec status broadcast
        mInOrder.verify(mAdapterService, timeout(TIMEOUT.toMillis()).times(0))
                .sendBroadcast(any(), any(), any());
    }

    /**
     * Helper function to test okToConnect() method.
     *
     * @param device test device
     * @param bondState bond state value, could be invalid
     * @param priority value, could be invalid, could be invalid
     * @param expected expected result from okToConnect()
     */
    private void testOkToConnectCase(
            BluetoothDevice device, int bondState, int priority, boolean expected) {
        doReturn(bondState).when(mAdapterService).getBondState(device);
        doReturn(priority)
                .when(mAdapterService)
                .getProfileConnectionPolicy(device, BluetoothProfile.A2DP);

        // Test when the AdapterService is in non-quiet mode: the result should not depend
        // on whether the connection request is outgoing or incoming.
        doReturn(false).when(mAdapterService).isQuietModeEnabled();
        assertThat(mA2dpService.okToConnect(device, true)).isEqualTo(expected); // Outgoing
        assertThat(mA2dpService.okToConnect(device, false)).isEqualTo(expected); // Incoming

        // Test when the AdapterService is in quiet mode: the result should always be
        // false when the connection request is incoming.
        doReturn(true).when(mAdapterService).isQuietModeEnabled();
        if (Flags.limitQuietModeToAutoconnect()) {
            assertThat(mA2dpService.okToConnect(device, true)).isEqualTo(expected); // Outgoing
            assertThat(mA2dpService.okToConnect(device, false)).isEqualTo(expected); // Incoming
        } else {
            assertThat(mA2dpService.okToConnect(device, true)).isEqualTo(expected); // Outgoing
            assertThat(mA2dpService.okToConnect(device, false)).isFalse(); // Incoming
        }
    }

    /**
     * Helper function to test updateOptionalCodecsSupport() method
     *
     * @param previousSupport previous optional codec support status
     * @param support new optional codec support status
     * @param previousEnabled previous optional codec enable status
     * @param verifySupportTime verify times of optional codec set to support
     * @param verifyNotSupportTime verify times of optional codec set to not support
     */
    private void testUpdateOptionalCodecsSupportCase(
            int previousSupport,
            boolean support,
            int previousEnabled,
            int verifySupportTime,
            int verifyNotSupportTime) {
        doReturn(true).when(mMockNativeInterface).setActiveDevice(any(BluetoothDevice.class));

        BluetoothCodecConfig codecConfigSbc =
                buildBluetoothCodecConfig(
                        BluetoothCodecConfig.SOURCE_CODEC_TYPE_SBC,
                        BluetoothCodecConfig.CODEC_PRIORITY_DEFAULT,
                        BluetoothCodecConfig.SAMPLE_RATE_44100,
                        BluetoothCodecConfig.BITS_PER_SAMPLE_16,
                        BluetoothCodecConfig.CHANNEL_MODE_STEREO,
                        0,
                        0,
                        0,
                        0); // Codec-specific fields
        BluetoothCodecConfig codecConfigAac =
                buildBluetoothCodecConfig(
                        BluetoothCodecConfig.SOURCE_CODEC_TYPE_AAC,
                        BluetoothCodecConfig.CODEC_PRIORITY_DEFAULT,
                        BluetoothCodecConfig.SAMPLE_RATE_44100,
                        BluetoothCodecConfig.BITS_PER_SAMPLE_16,
                        BluetoothCodecConfig.CHANNEL_MODE_STEREO,
                        0,
                        0,
                        0,
                        0); // Codec-specific fields

        BluetoothCodecConfig[] codecsLocalCapabilities;
        BluetoothCodecConfig[] codecsSelectableCapabilities;
        if (support) {
            codecsLocalCapabilities = new BluetoothCodecConfig[2];
            codecsSelectableCapabilities = new BluetoothCodecConfig[2];
            codecsLocalCapabilities[0] = codecConfigSbc;
            codecsLocalCapabilities[1] = codecConfigAac;
            codecsSelectableCapabilities[0] = codecConfigSbc;
            codecsSelectableCapabilities[1] = codecConfigAac;
        } else {
            codecsLocalCapabilities = new BluetoothCodecConfig[1];
            codecsSelectableCapabilities = new BluetoothCodecConfig[1];
            codecsLocalCapabilities[0] = codecConfigSbc;
            codecsSelectableCapabilities[0] = codecConfigSbc;
        }
        BluetoothCodecConfig[] badCodecsSelectableCapabilities;
        badCodecsSelectableCapabilities = new BluetoothCodecConfig[1];
        badCodecsSelectableCapabilities[0] = codecConfigAac;

        BluetoothCodecStatus codecStatus =
                new BluetoothCodecStatus(
                        codecConfigSbc,
                        Arrays.asList(codecsLocalCapabilities),
                        Arrays.asList(codecsSelectableCapabilities));
        BluetoothCodecStatus badCodecStatus =
                new BluetoothCodecStatus(
                        codecConfigAac,
                        Arrays.asList(codecsLocalCapabilities),
                        Arrays.asList(badCodecsSelectableCapabilities));

        doReturn(previousSupport).when(mStorage).getA2dpOptionalCodecsSupported(mDevice);
        doReturn(previousEnabled).when(mStorage).getA2dpOptionalCodecsEnabled(mDevice);

        // Generate connection request from native with bad codec status
        connectDeviceWithCodecStatus(mDevice, badCodecStatus);
        generateConnectionMessageFromNative(mDevice, STATE_DISCONNECTED, STATE_CONNECTED);

        // Generate connection request from native with good codec status
        connectDeviceWithCodecStatus(mDevice, codecStatus);
        generateConnectionMessageFromNative(mDevice, STATE_DISCONNECTED, STATE_CONNECTED);

        // Check optional codec status is set properly
        verify(mStorage, times(verifyNotSupportTime))
                .setA2dpOptionalCodecsSupported(
                        mDevice, BluetoothA2dp.OPTIONAL_CODECS_NOT_SUPPORTED);
        verify(mStorage, times(verifySupportTime))
                .setA2dpOptionalCodecsSupported(mDevice, BluetoothA2dp.OPTIONAL_CODECS_SUPPORTED);
        if (support) {
            if (Flags.a2dpMergeOptionalCodecsEnableDisableApi()) {
                if (previousEnabled == BluetoothA2dp.OPTIONAL_CODECS_PREF_DISABLED) {
                    mExpectedDisableStorageCalls++;
                } else {
                    mExpectedEnableStorageCalls++;
                }
            } else {
                if (previousEnabled == BluetoothA2dp.OPTIONAL_CODECS_PREF_UNKNOWN) {
                    mExpectedEnableStorageCalls++;
                }
            }
        }

        verify(mStorage, times(mExpectedEnableStorageCalls))
                .setA2dpOptionalCodecsEnabled(mDevice, BluetoothA2dp.OPTIONAL_CODECS_PREF_ENABLED);
        if (Flags.a2dpMergeOptionalCodecsEnableDisableApi()) {
            verify(mStorage, times(mExpectedDisableStorageCalls))
                    .setA2dpOptionalCodecsEnabled(
                            mDevice, BluetoothA2dp.OPTIONAL_CODECS_PREF_DISABLED);
        }
    }

    private static BluetoothCodecConfig buildBluetoothCodecConfig(
            int sourceCodecType,
            int codecPriority,
            int sampleRate,
            int bitsPerSample,
            int channelMode,
            long codecSpecific1,
            long codecSpecific2,
            long codecSpecific3,
            long codecSpecific4) {
        return new BluetoothCodecConfig.Builder()
                .setCodecType(sourceCodecType)
                .setCodecPriority(codecPriority)
                .setSampleRate(sampleRate)
                .setBitsPerSample(bitsPerSample)
                .setChannelMode(channelMode)
                .setCodecSpecific1(codecSpecific1)
                .setCodecSpecific2(codecSpecific2)
                .setCodecSpecific3(codecSpecific3)
                .setCodecSpecific4(codecSpecific4)
                .build();
    }

    // Dispatch messages for the A2dpService looper, and validate
    // that at least one message was handled.
    private void dispatchAtLeastOneMessage() {
        assertThat(mLooper.dispatchAll()).isGreaterThan(0);
    }

    // Validate that no messages are pending on the A2dpService looper.
    private void dispatchNoMessages() {
        assertThat(mLooper.dispatchAll()).isEqualTo(0);
    }

    private void moveTimeForward(long millis) {
        mLooper.moveTimeForward(millis);
    }
}
