/// One network of the device's scan list (`AT+WSCAN`): its strongest BSS.
///
/// A network that broadcasts on both bands appears once, as the stronger BSS.
class WifiNetwork {
  final String ssid;

  /// `"2.4"`, `"5"` or `"6"`: the band of the network's strongest BSS.
  final String band;

  final int channel;
  final int rssiDbm;

  /// `open`, `wpa2`, `wpa3`, `wpa`, `wep`, `enterprise` or `other`.
  final String security;

  const WifiNetwork({
    required this.ssid,
    required this.band,
    required this.channel,
    required this.rssiDbm,
    required this.security,
  });

  factory WifiNetwork.fromJson(Map<String, dynamic> json) => WifiNetwork(
        ssid: (json['ssid'] ?? '').toString(),
        band: (json['band'] ?? '').toString(),
        channel: _integer(json['ch']),
        rssiDbm: _integer(json['rssi']),
        security: (json['sec'] ?? '').toString(),
      );

  /// What this firmware joins: an open network, or WPA2 with a password (a
  /// WPA2/WPA3 network included). WPA3-only, WPA, WEP and enterprise are not.
  bool get joinable => security == 'open' || security == 'wpa2';

  bool get needsPassword => security != 'open';

  @override
  String toString() =>
      'WifiNetwork($ssid, $band GHz, ch$channel, $rssiDbm dBm, $security)';
}

/// The router session (`AT+WSTA`): the Clip is a station on a LAN.
class RouterConnection {
  final bool running;

  /// The network the device saved: also when the session is not running.
  final String? ssid;

  /// The address the router leased: the UDP target while the session runs.
  final String? ip;
  final int? port;

  const RouterConnection({
    required this.running,
    this.ssid,
    this.ip,
    this.port,
  });

  factory RouterConnection.fromJson(Map<String, dynamic> json) {
    final data = json['data'] is Map<String, dynamic>
        ? json['data'] as Map<String, dynamic>
        : json;
    return RouterConnection(
      running: data['running'] == true || data['mode'] == 'sta',
      ssid: _text(data['ssid']),
      ip: _text(data['ip']),
      port: _nullableInteger(data['port']),
    );
  }

  @override
  String toString() =>
      'RouterConnection(running=$running, ssid=$ssid, ip=$ip:$port)';
}

String? _text(Object? value) {
  final text = (value ?? '').toString().trim();
  return text.isEmpty ? null : text;
}

int _integer(Object? value) => _nullableInteger(value) ?? 0;

int? _nullableInteger(Object? value) {
  if (value is int) return value;
  if (value is num) return value.toInt();
  if (value is String) return int.tryParse(value);
  return null;
}
