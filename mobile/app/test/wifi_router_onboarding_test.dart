import 'package:flutter_test/flutter_test.dart';
import 'package:respeaker_app/src/features/device/presentation/wifi_router_onboarding.dart';
import 'package:sensecraft_voice/sensecraft_voice.dart';

/// The device side of the router-mode page: what it is asked and what it
/// answers, without a Clip.
class _FakeDevice {
  RouterConnection session = const RouterConnection(running: false, ssid: 'Old');
  List<WifiNetwork> networks = [
    network('A'),
    network('B', security: 'open'),
    network('C', security: 'wpa3'),
  ];
  Object? scanError;
  Object? joinError;
  final joins = <(String, String?)>[];
  int scans = 0;
  int leaves = 0;

  late final WifiRouterOnboarding flow = WifiRouterOnboarding(
    scan: ({bool rescan = true}) async {
      scans++;
      if (scanError != null) throw scanError!;
      return networks;
    },
    status: () async => session,
    join: (ssid, {password}) async {
      if (joinError != null) throw joinError!;
      joins.add((ssid, password));
      session = RouterConnection(running: true, ssid: ssid, ip: '192.168.1.9', port: 8089);
      return session;
    },
    leave: () async {
      leaves++;
      session = RouterConnection(running: false, ssid: session.ssid);
    },
  );
}

WifiNetwork network(String ssid, {String security = 'wpa2'}) => WifiNetwork.fromJson({
      'ssid': ssid,
      'band': '5',
      'ch': 36,
      'rssi': -40,
      'sec': security,
    });

void main() {
  test('opening the page reads the session and scans once when not on a router',
      () async {
    final device = _FakeDevice();
    await device.flow.load();
    expect(device.scans, 1);
    expect(device.flow.networks.map((n) => n.ssid), ['A', 'B', 'C']);
    expect(device.flow.router?.ssid, 'Old');
    expect(device.flow.connected, isFalse);
    expect(device.flow.busy, isFalse);
    expect(device.flow.error, isNull);
  });

  test('a session that runs is not scanned for', () async {
    final device = _FakeDevice();
    device.session = const RouterConnection(running: true, ssid: 'Old', ip: '10.0.0.2', port: 8089);
    await device.flow.load();
    expect(device.scans, 0);
    expect(device.flow.connected, isTrue);
    expect(device.flow.router?.ip, '10.0.0.2');
  });

  test('a scan the device refuses keeps its words and ends busy', () async {
    final device = _FakeDevice();
    device.scanError = StateError('AT+WSCAN failed: WiFi is running, turn it off first');
    await device.flow.load();
    expect(device.flow.error, 'AT+WSCAN failed: WiFi is running, turn it off first');
    expect(device.flow.busy, isFalse);
    expect(device.flow.activity, WifiRouterActivity.none);
  });

  test('a network the firmware cannot join is not a choice', () async {
    final device = _FakeDevice();
    await device.flow.load();
    device.flow.pick(device.networks[2]); // wpa3
    expect(device.flow.picked, isNull);
    device.flow.pick(device.networks[0]);
    expect(device.flow.picked?.ssid, 'A');
  });

  test('joining sends the picked network and its password, then shows the address',
      () async {
    final device = _FakeDevice();
    await device.flow.load();
    device.flow.pick(device.networks[0]);
    await device.flow.joinPicked('secret123');
    expect(device.joins, [('A', 'secret123')]);
    expect(device.flow.connected, isTrue);
    expect(device.flow.router?.ip, '192.168.1.9');
    expect(device.flow.router?.port, 8089);
    expect(device.flow.picked, isNull);
    expect(device.flow.error, isNull);
  });

  test('an open network is joined without a password', () async {
    final device = _FakeDevice();
    await device.flow.load();
    device.flow.pick(device.networks[1]);
    await device.flow.joinPicked('typed anyway');
    expect(device.joins, [('B', null)]);
  });

  test('a password the router did not take keeps the stage the device names',
      () async {
    final device = _FakeDevice();
    device.joinError = StateError('AT+WSTA failed: Failed to connect (sta:assoc=2@3,4012 rc=-116 c=1/0/3 m=0)');
    await device.flow.load();
    device.flow.pick(device.networks[0]);
    await device.flow.joinPicked('wrong-password');
    expect(device.flow.connected, isFalse);
    expect(device.flow.error, contains('sta:assoc=2'));
    expect(device.flow.picked?.ssid, 'A'); // still chosen, to try again
  });

  test('a name the SDK refuses is described too', () async {
    expect(describeRouterError(ArgumentError('password must be empty for an open network or contain 8..64 bytes')),
        'password must be empty for an open network or contain 8..64 bytes');
    expect(describeRouterError(Exception('boom')), contains('boom'));
  });

  test('leaving ends the session and keeps the saved network', () async {
    final device = _FakeDevice();
    device.session = const RouterConnection(running: true, ssid: 'Old', ip: '10.0.0.2', port: 8089);
    await device.flow.load();
    await device.flow.leaveRouter();
    expect(device.leaves, 1);
    expect(device.flow.connected, isFalse);
    expect(device.flow.router?.ssid, 'Old');
  });

  test('a rescan that no longer lists the picked network drops the pick', () async {
    final device = _FakeDevice();
    await device.flow.load();
    device.flow.pick(device.networks[0]);
    device.networks = [network('B', security: 'open')];
    await device.flow.rescan();
    expect(device.flow.picked, isNull);
    expect(device.scans, 2);
  });
}
