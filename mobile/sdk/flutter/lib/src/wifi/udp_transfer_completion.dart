/// Ends a Wi-Fi (UDP) download when the device's last frame is lost.
///
/// The firmware sends `TRANSFER_DONE` once and never repeats it. Over UDP
/// every file is CRC-checked and acknowledged, so once each file this run is
/// owed has arrived, the download is complete whether or not that frame shows
/// up. A session that is still being recorded grows while it is read, so over
/// BLE that frame stays the only end.
class UdpTransferCompletion {
  UdpTransferCompletion({
    required int totalFiles,
    String? startFile,
    this.grace = defaultGrace,
    DateTime Function()? now,
  })  : expectedFiles = expectedFileCount(
          totalFiles: totalFiles,
          startFile: startFile,
        ),
        _now = now ?? DateTime.now;

  /// How long `TRANSFER_DONE` gets after the last expected file arrived.
  static const Duration defaultGrace = Duration(seconds: 3);

  /// The files this run is sent, counted from the one a resume starts at.
  ///
  /// `null` when the device did not say, or when that start lies beyond the
  /// end of the session: then only `TRANSFER_DONE` can end the run.
  final int? expectedFiles;

  final Duration grace;
  final DateTime Function() _now;
  final Set<String> _files = <String>{};
  DateTime? _allInAt;

  static int? expectedFileCount({
    required int totalFiles,
    String? startFile,
  }) {
    if (totalFiles <= 0) return null;
    final digits = startFile == null
        ? null
        : RegExp(r'^\s*(\d+)').firstMatch(startFile)?.group(1);
    final first = int.tryParse(digits ?? '') ?? 1;
    final count = totalFiles - first + 1;
    return count > 0 ? count : null;
  }

  /// The device started a file. A file that is sent again means the ACK of
  /// its first copy was lost: the download is not complete while it runs.
  void fileStarted() {
    _allInAt = null;
  }

  /// A file that passed its CRC32. `true` once every expected file is in.
  bool addFile(String name) {
    _files.add(name);
    final expected = expectedFiles;
    if (expected == null || _files.length < expected) return false;
    _allInAt ??= _now();
    return true;
  }

  /// How much longer `TRANSFER_DONE` may take. `null` while a file is still
  /// owed or being sent.
  Duration? timeLeft([DateTime? at]) {
    final allIn = _allInAt;
    if (allIn == null) return null;
    return grace - (at ?? _now()).difference(allIn);
  }

  /// Every expected file is in and `TRANSFER_DONE` did not come in time.
  bool get isComplete => (timeLeft() ?? const Duration(seconds: 1)) <= Duration.zero;
}
