import 'dart:convert';

import '../at/at_transport.dart';
import '../models/wifi_network.dart';

/// Sends one AT command and answers with its JSON reply.
typedef AtCommandSender = Future<Map<String, dynamic>> Function(
  String command, {
  Duration timeout,
});

/// Router mode: the Clip joins the user's router instead of hosting an access
/// point (`AT+WSCAN`, `AT+WSTA`). Phone and Clip then share the LAN, and the
/// phone keeps its internet connection.
///
/// The onboarding flow is [scanNetworks] → the user picks a [WifiNetwork] and
/// types its password → [join]. The BLE link carries these commands; it must
/// stay connected for them.
class RouterConnector {
  RouterConnector({required AtTransport at}) : _send = at.send;

  /// Tests and other transports provide the sender themselves.
  RouterConnector.withSender(AtCommandSender send) : _send = send;

  final AtCommandSender _send;

  /// A scan powers the radio for seconds: 4–8 s measured on the bench.
  static const Duration scanTimeout = Duration(seconds: 30);

  /// The device waits up to 40 s for the association and the leased address.
  static const Duration joinTimeout = Duration(seconds: 60);

  static const Duration queryTimeout = Duration(seconds: 10);

  /// The networks in range, strongest first.
  ///
  /// [rescan] false reads the list of the last scan at once. The device
  /// refuses a scan while its Wi-Fi is up, a recording runs or the battery is
  /// below the Wi-Fi floor: the [StateError] then carries the device's reason.
  Future<List<WifiNetwork>> scanNetworks({bool rescan = true}) async {
    final command = rescan ? 'AT+WSCAN' : 'AT+WSCAN?';
    final first = _data(await _send(command, timeout: scanTimeout), command);
    final networks = <WifiNetwork>[...networksOf(first)];
    final total = _integer(first['total']);
    var page = 2;
    while (networks.length < total) {
      final next = 'AT+WSCAN?$page';
      final data = _data(await _send(next, timeout: queryTimeout), next);
      final received = networksOf(data);
      if (received.isEmpty) break; // a page beyond the end
      networks.addAll(received);
      page++;
    }
    return networks;
  }

  /// The router session: running or not, the saved network, the LAN address.
  Future<RouterConnection> status() async {
    const command = 'AT+WSTA?';
    return RouterConnection.fromJson(
      _data(await _send(command, timeout: queryTimeout), command),
    );
  }

  /// Join a network and wait for the address it leases.
  ///
  /// An open network takes no [password] (`null` or `''`). Only
  /// [WifiNetwork.joinable] networks can be joined. The network is saved on
  /// the device: [rejoin] connects to it again later. A recording must not be
  /// running, and the device's Wi-Fi must be off.
  Future<RouterConnection> join(String ssid, {String? password}) async {
    final command =
        'AT+WSTA=${checkedSsid(ssid)},${checkedPassword(password ?? '')}';
    return RouterConnection.fromJson(
      _data(await _send(command, timeout: joinTimeout), 'AT+WSTA'),
    );
  }

  /// Join the saved network again.
  Future<RouterConnection> rejoin() async {
    const command = 'AT+WSTA=on';
    return RouterConnection.fromJson(
      _data(await _send(command, timeout: joinTimeout), command),
    );
  }

  /// Leave the network. The saved network stays, and the device's own access
  /// point is what `AT+WIFI=on` brings up again.
  Future<void> leave() async {
    const command = 'AT+WSTA=off';
    _data(await _send(command, timeout: queryTimeout), command);
  }

  /// The networks of one page of a scan reply.
  static List<WifiNetwork> networksOf(Map<String, dynamic> data) {
    final values = data['networks'];
    if (values is! List) {
      throw const FormatException('AT+WSCAN reply has no networks list');
    }
    return values
        .whereType<Map<String, dynamic>>()
        .map(WifiNetwork.fromJson)
        .toList(growable: false);
  }

  /// A network name the device accepts: 1..32 UTF-8 bytes, and nothing the
  /// device cannot take back — it splits the command on the first comma and
  /// puts the name unescaped into its JSON answers. An [ArgumentError]
  /// otherwise.
  static String checkedSsid(String ssid) {
    final bytes = utf8.encode(ssid);
    if (bytes.isEmpty || bytes.length > 32) {
      throw ArgumentError('ssid must contain 1..32 UTF-8 bytes');
    }
    if (_forbidden.hasMatch(ssid)) {
      throw ArgumentError(
        'ssid cannot contain control characters, a comma, a quote or a backslash',
      );
    }
    return ssid;
  }

  /// A WPA2 password of 8..64 bytes, or `''` for an open network.
  static String checkedPassword(String password) {
    final bytes = utf8.encode(password);
    if (bytes.isNotEmpty && (bytes.length < 8 || bytes.length > 64)) {
      throw ArgumentError(
        'password must be empty for an open network or contain 8..64 bytes',
      );
    }
    if (_control.hasMatch(password)) {
      throw ArgumentError('password cannot contain control characters');
    }
    return password;
  }

  static final RegExp _control = RegExp(r'[\x00-\x1f\x7f]');
  static final RegExp _forbidden = RegExp(r'[\x00-\x1f\x7f,"\\]');

  static Map<String, dynamic> _data(
    Map<String, dynamic> reply,
    String command,
  ) {
    if (reply['ok'] != true) {
      throw StateError('$command failed: ${failureDetail(reply)}');
    }
    final data = reply['data'];
    return data is Map<String, dynamic> ? data : const <String, dynamic>{};
  }

  /// The device's reason in a refusal, wherever the firmware puts it.
  static String failureDetail(Map<String, dynamic> reply) {
    for (final source in [reply, reply['data']]) {
      if (source is Map<String, dynamic>) {
        for (final key in ['msg', 'message', 'error']) {
          final value = source[key];
          if (value != null && value.toString().isNotEmpty) {
            return value.toString();
          }
        }
      }
    }
    return reply.toString();
  }
}

int _integer(Object? value) {
  if (value is int) return value;
  if (value is num) return value.toInt();
  if (value is String) return int.tryParse(value) ?? 0;
  return 0;
}
