import 'package:flutter/foundation.dart';
import 'package:sensecraft_voice/sensecraft_voice.dart';

/// The device work of the router-mode page. The page passes the SDK's
/// [RouterConnector] methods; tests pass their own.
typedef RouterScan = Future<List<WifiNetwork>> Function({bool rescan});
typedef RouterStatus = Future<RouterConnection> Function();
typedef RouterJoin = Future<RouterConnection> Function(
  String ssid, {
  String? password,
});
typedef RouterLeave = Future<void> Function();

/// What the page is waiting for.
enum WifiRouterActivity { none, scanning, joining, leaving }

/// What the router-mode page shows: the session, the networks in range and
/// the one the user picked.
///
/// A failure keeps the device's own words in [error] — a scan refused while
/// the device's Wi-Fi is up, a password the router did not take — so the page
/// can show them as they are.
class WifiRouterOnboarding extends ChangeNotifier {
  WifiRouterOnboarding({
    required this.scan,
    required this.status,
    required this.join,
    required this.leave,
  });

  final RouterScan scan;
  final RouterStatus status;
  final RouterJoin join;
  final RouterLeave leave;

  RouterConnection? _router;
  List<WifiNetwork> _networks = const [];
  WifiNetwork? _picked;
  WifiRouterActivity _activity = WifiRouterActivity.none;
  String? _error;

  /// The session as the device reports it: the saved network, the LAN
  /// address while it runs.
  RouterConnection? get router => _router;

  /// The networks of the last scan, strongest first.
  List<WifiNetwork> get networks => _networks;

  /// The network the user picked, if it is still among [networks].
  WifiNetwork? get picked => _picked;

  /// A scan, a join or a leave is running.
  bool get busy => _activity != WifiRouterActivity.none;

  WifiRouterActivity get activity => _activity;

  /// Why the last step failed, in the device's words.
  String? get error => _error;

  bool get connected => _router?.running == true;

  /// The session, then — while the Clip is not on a router — a first scan.
  Future<void> load() async {
    await _run(() async {
      _router = await status();
      if (_router?.running != true) {
        _networks = await scan();
        _dropPickedIfGone();
      }
    }, WifiRouterActivity.scanning);
  }

  Future<void> rescan() async {
    await _run(() async {
      _networks = await scan();
      _dropPickedIfGone();
    }, WifiRouterActivity.scanning);
  }

  /// A network the firmware cannot join is not a choice.
  void pick(WifiNetwork network) {
    if (!network.joinable) return;
    _picked = network;
    _error = null;
    notifyListeners();
  }

  /// Join the picked network. An open network takes no password.
  Future<void> joinPicked(String? password) async {
    final picked = _picked;
    if (picked == null) return;
    final secret = picked.needsPassword ? (password ?? '') : null;
    await _run(() async {
      _router = await join(picked.ssid, password: secret);
      _picked = null;
    }, WifiRouterActivity.joining);
  }

  /// Leave the network. The device keeps the network's credentials.
  Future<void> leaveRouter() async {
    await _run(() async {
      await leave();
      _router = await status();
    }, WifiRouterActivity.leaving);
  }

  void _dropPickedIfGone() {
    final picked = _picked;
    if (picked == null) return;
    final stillListed = _networks.any((n) => n.ssid == picked.ssid);
    if (!stillListed) _picked = null;
  }

  Future<void> _run(Future<void> Function() work, WifiRouterActivity activity) async {
    _activity = activity;
    _error = null;
    notifyListeners();
    try {
      await work();
    } catch (e) {
      _error = describeRouterError(e);
    }
    _activity = WifiRouterActivity.none;
    notifyListeners();
  }
}

/// A failed router-mode step in words the user can read: the SDK raises
/// [StateError] with the device's message and [ArgumentError] for a name or
/// password the device cannot take.
String describeRouterError(Object error) {
  if (error is StateError) return error.message;
  if (error is ArgumentError) {
    final message = error.message;
    return message == null ? error.name ?? 'Invalid input' : message.toString();
  }
  return error.toString();
}
