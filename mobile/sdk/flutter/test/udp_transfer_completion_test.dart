import 'dart:convert';
import 'dart:io';
import 'dart:typed_data';

import 'package:flutter_test/flutter_test.dart';
import 'package:sensecraft_voice/sensecraft_voice.dart';

const _sid = '20260716022113';

void main() {
  group('UdpTransferCompletion', () {
    test('counts the files a run is sent, from the one a resume starts at', () {
      expect(
        UdpTransferCompletion.expectedFileCount(totalFiles: 30, startFile: null),
        30,
      );
      expect(
        UdpTransferCompletion.expectedFileCount(
          totalFiles: 30,
          startFile: '0016.opus',
        ),
        15,
      );
      expect(
        UdpTransferCompletion.expectedFileCount(totalFiles: 0, startFile: null),
        isNull,
      );
      // A resume beyond the end of the session: the device sends its last
      // file and waits. Only TRANSFER_DONE can end that run.
      expect(
        UdpTransferCompletion.expectedFileCount(
          totalFiles: 3,
          startFile: '0009.opus',
        ),
        isNull,
      );
    });

    test('is complete only after every expected file, once each', () {
      var now = DateTime(2026, 12, 10, 12);
      final c = UdpTransferCompletion(
        totalFiles: 2,
        now: () => now,
        grace: const Duration(seconds: 3),
      );
      expect(c.timeLeft(), isNull);
      expect(c.addFile('0001.opus'), isFalse);
      expect(c.addFile('0001.opus'), isFalse, reason: 'sent again, not a new file');
      expect(c.addFile('0002.opus'), isTrue);
      expect(c.timeLeft(), const Duration(seconds: 3));
      now = now.add(const Duration(seconds: 2));
      expect(c.isComplete, isFalse);
      now = now.add(const Duration(seconds: 2));
      expect(c.isComplete, isTrue);
    });

    test('waits for a file that is sent again during the grace', () {
      var now = DateTime(2026, 12, 10, 12);
      final c = UdpTransferCompletion(
        totalFiles: 1,
        now: () => now,
        grace: const Duration(seconds: 3),
      );
      expect(c.addFile('0001.opus'), isTrue);
      // Its ACK was lost, so the device sends it once more.
      c.fileStarted();
      expect(c.timeLeft(), isNull);
      now = now.add(const Duration(seconds: 30));
      expect(c.isComplete, isFalse);
      expect(c.addFile('0001.opus'), isTrue);
      expect(c.timeLeft(), const Duration(seconds: 3));
      now = now.add(const Duration(seconds: 4));
      expect(c.isComplete, isTrue);
    });

    test('without a file count only TRANSFER_DONE ends the run', () {
      final c = UdpTransferCompletion(totalFiles: 0);
      expect(c.addFile('0001.opus'), isFalse);
      expect(c.isComplete, isFalse);
    });
  });

  group('ClipUdpSyncClient.downloadSession over loopback', () {
    late Directory dir;
    late _FakeDevice device;

    setUp(() async {
      dir = Directory.systemTemp.createTempSync('clip_udp_test');
      device = await _FakeDevice.start();
    });

    tearDown(() async {
      device.dispose();
      await dir.delete(recursive: true);
    });

    Future<ClipUdpSyncClient> connect({Duration? grace}) async {
      final client = ClipUdpSyncClient(
        receiveTimeout: const Duration(milliseconds: 200),
        transferDoneGrace: grace ?? const Duration(milliseconds: 300),
      );
      await client.connect('127.0.0.1', device.port);
      return client;
    }

    test('ends without TRANSFER_DONE once every file is in', () async {
      device.plan(files: ['0001.opus', '0002.opus'], transferDone: false);
      final client = await connect();
      addTearDown(client.dispose);
      final watch = Stopwatch()..start();
      final bytes = await client.downloadSession(
        sessionId: _sid,
        sessionDir: dir.path,
      );
      watch.stop();
      expect(bytes, _FakeDevice.payload.length * 2);
      expect(watch.elapsed, lessThan(const Duration(seconds: 5)));
      expect(device.acks, [true, true]);
      expect(device.lastCommand, 'AT+DOWNLOAD=$_sid');
      for (final name in ['0001.opus', '0002.opus']) {
        expect(File('${dir.path}/$name').readAsBytesSync(), _FakeDevice.payload);
      }
    });

    test('TRANSFER_DONE still ends the download at once', () async {
      device.plan(files: ['0001.opus', '0002.opus'], transferDone: true);
      final client = await connect();
      addTearDown(client.dispose);
      final watch = Stopwatch()..start();
      final bytes = await client.downloadSession(
        sessionId: _sid,
        sessionDir: dir.path,
      );
      watch.stop();
      expect(bytes, _FakeDevice.payload.length * 2);
      expect(watch.elapsed, lessThan(const Duration(milliseconds: 300)));
    });

    test('a resume counts only the files from its start file on', () async {
      device.plan(
        files: ['0002.opus', '0003.opus'],
        transferDone: false,
        filesInSession: 3,
      );
      final client = await connect();
      addTearDown(client.dispose);
      final bytes = await client.downloadSession(
        sessionId: _sid,
        sessionDir: dir.path,
        startFile: '0002.opus',
      );
      expect(bytes, _FakeDevice.payload.length * 2);
      expect(device.lastCommand, 'AT+DOWNLOAD=$_sid:0002.opus');
      expect(File('${dir.path}/0003.opus').existsSync(), isTrue);
    });

    test('a file missing from the card is not taken as complete', () async {
      device.plan(files: ['0001.opus'], filesInSession: 2, transferDone: false);
      final client = await connect();
      addTearDown(client.dispose);
      var cancelled = false;
      var finished = false;
      final run = client.downloadSession(
        sessionId: _sid,
        sessionDir: dir.path,
        shouldCancel: () => cancelled,
      ).then((bytes) {
        finished = true;
        return bytes;
      });
      await Future<void>.delayed(const Duration(milliseconds: 1200));
      expect(finished, isFalse, reason: 'one of two files is in');
      cancelled = true;
      await run;
      expect(device.cancelled, isTrue);
    });

    test('a file sent again during the grace is acknowledged first', () async {
      const longGrace = Duration(milliseconds: 1500);
      device.plan(
        files: ['0001.opus', '0002.opus'],
        transferDone: false,
        repeatLastAfter: const Duration(milliseconds: 300),
      );
      final client = await connect(grace: longGrace);
      addTearDown(client.dispose);
      final bytes = await client.downloadSession(
        sessionId: _sid,
        sessionDir: dir.path,
      );
      expect(bytes, _FakeDevice.payload.length * 3);
      expect(device.acks, [true, true, true]);
    });

    test('nothing that starts after the grace is waited for', () async {
      device.plan(
        files: ['0001.opus', '0002.opus'],
        transferDone: false,
        repeatLastAfter: const Duration(milliseconds: 900),
      );
      final client = await connect(grace: const Duration(milliseconds: 300));
      addTearDown(client.dispose);
      final watch = Stopwatch()..start();
      final bytes = await client.downloadSession(
        sessionId: _sid,
        sessionDir: dir.path,
      );
      watch.stop();
      expect(bytes, _FakeDevice.payload.length * 2);
      expect(watch.elapsed, lessThan(const Duration(milliseconds: 900)));
      expect(device.acks, [true, true]);
    });
  });
}

/// Answers AT commands and streams files like the firmware, on loopback.
class _FakeDevice {
  static final Uint8List payload = Uint8List.fromList(List.generate(300, (i) => i & 0xff));

  final RawDatagramSocket _socket;
  final List<bool> acks = <bool>[];
  String? lastCommand;
  bool cancelled = false;

  List<String> _files = const [];
  int _filesInSession = 0;
  bool _transferDone = true;
  Duration? _repeatLastAfter;

  _FakeDevice(this._socket) {
    _socket.listen((event) {
      if (event != RawSocketEvent.read) return;
      while (true) {
        final dg = _socket.receive();
        if (dg == null) return;
        _onDatagram(dg.data, dg.port);
      }
    });
  }

  static Future<_FakeDevice> start() async =>
      _FakeDevice(await RawDatagramSocket.bind(InternetAddress.loopbackIPv4, 0));

  int get port => _socket.port;

  void plan({
    required List<String> files,
    bool transferDone = true,
    int filesInSession = 0,
    Duration? repeatLastAfter,
  }) {
    _files = files;
    _transferDone = transferDone;
    _filesInSession = filesInSession;
    _repeatLastAfter = repeatLastAfter;
  }

  void dispose() => _socket.close();

  void _send(List<int> frame, int port) {
    _socket.send(frame, InternetAddress.loopbackIPv4, port);
  }

  void _reply(String json, int port) {
    final body = utf8.encode(json);
    _send([0x20, body.length & 0xff, body.length >> 8, ...body], port);
  }

  Future<void> _onDatagram(Uint8List data, int port) async {
    if (data.isNotEmpty && data[0] == 0x03) {
      acks.add(data[1] == 0x00);
      return;
    }
    final text = utf8.decode(data, allowMalformed: true);
    if (!text.startsWith('AT')) return; // wake-up and heartbeats
    final command = text.trim();
    lastCommand = command;
    if (command == 'AT+LIST=$_sid') {
      _reply(
        '{"ok":true,"data":{"files":${_filesInSession > 0 ? _filesInSession : _files.length},'
        '"size":${payload.length * _files.length}}}',
        port,
      );
    } else if (command.startsWith('AT+DOWNLOAD=')) {
      _reply('{"ok":true,"data":{"state":"transmitting","total":$_filesInSession}}', port);
      await _stream(port);
    } else if (command == 'AT+CANCEL') {
      cancelled = true;
      _reply('{"ok":true,"data":{"cancel":"ok"}}', port);
    } else {
      _reply('{"ok":true,"data":{}}', port);
    }
  }

  Future<void> _stream(int port) async {
    for (final name in _files) {
      _file(name, port);
    }
    if (_repeatLastAfter != null) {
      await Future<void>.delayed(_repeatLastAfter!);
      _file(_files.last, port);
    }
    if (_transferDone) {
      final sid = utf8.encode(_sid);
      final count = _files.length;
      _send([0x12, sid.length, ...sid, count & 0xff, (count >> 8) & 0xff, 0, 0], port);
    }
  }

  void _file(String name, int port) {
    final encoded = utf8.encode(name);
    final size = payload.length;
    _send([0x10, encoded.length, ...encoded, size & 0xff, (size >> 8) & 0xff, 0, 0], port);
    final crc = crc32Ieee(payload);
    _send(
      [0x01, 0, 0, size & 0xff, size >> 8, crc & 0xff, (crc >> 8) & 0xff, (crc >> 16) & 0xff, crc >> 24, ...payload],
      port,
    );
    _send([0x11, crc & 0xff, (crc >> 8) & 0xff, (crc >> 16) & 0xff, crc >> 24], port);
  }
}
