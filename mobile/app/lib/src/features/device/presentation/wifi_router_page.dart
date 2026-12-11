import 'package:flutter/material.dart';
import 'package:flutter_riverpod/flutter_riverpod.dart';
import 'package:go_router/go_router.dart';
import 'package:sensecraft_voice/sensecraft_voice.dart';

import '../../../app/theme/app_colors.dart';
import '../../../app/theme/app_radii.dart';
import '../../../app/theme/app_typography.dart';
import '../../../core/l10n/app_localizations.dart';
import '../../../core/widgets/app_pill_button.dart';
import '../data/device_repository.dart';
import 'device_controller.dart';
import 'wifi_router_onboarding.dart';

final _deviceByIdProvider = FutureProvider.family<Device?, String>((ref, id) async {
  ref.watch(deviceDbRevisionProvider);
  final repo = await ref.watch(deviceRepositoryProvider.future);
  return repo.getById(id);
});

/// Router-mode page.
///
/// Flow: read the session → scan the networks in range → the user taps one
/// and types its password → the Clip joins it. The commands travel over the
/// Bluetooth link; the SDK's [RouterConnector] sends them.
class WifiRouterPage extends ConsumerStatefulWidget {
  final String deviceId;

  const WifiRouterPage({super.key, required this.deviceId});

  @override
  ConsumerState<WifiRouterPage> createState() => _WifiRouterPageState();
}

class _WifiRouterPageState extends ConsumerState<WifiRouterPage> {
  WifiRouterOnboarding? _flow;
  final TextEditingController _password = TextEditingController();

  @override
  void initState() {
    super.initState();
    final connector =
        ref.read(deviceControllerProvider.notifier).wifiRouterConnector();
    if (connector == null) return; // no device connected: the page says so
    final flow = WifiRouterOnboarding(
      scan: ({bool rescan = true}) => connector.scanNetworks(rescan: rescan),
      status: connector.status,
      join: connector.join,
      leave: connector.leave,
    );
    _flow = flow;
    flow.addListener(_refresh);
    flow.load();
  }

  void _refresh() {
    if (mounted) setState(() {});
  }

  @override
  void dispose() {
    _flow?.removeListener(_refresh);
    _flow?.dispose();
    _password.dispose();
    super.dispose();
  }

  @override
  Widget build(BuildContext context) {
    final l10n = AppLocalizations.of(context)!;
    final flow = _flow;
    final asyncDevice = ref.watch(_deviceByIdProvider(widget.deviceId));
    final deviceName = asyncDevice.valueOrNull?.name ?? widget.deviceId;

    return Scaffold(
      backgroundColor: AppColors.appBackground,
      appBar: AppBar(
        title: Text(l10n.wifiRouterTitle),
        leading: IconButton(
          icon: const Icon(Icons.arrow_back),
          onPressed: flow?.busy == true ? null : () => context.pop(),
        ),
      ),
      body: SafeArea(
        child: flow == null
            ? Center(
                child: Padding(
                  padding: const EdgeInsets.all(24),
                  child: Text(
                    l10n.wifiRouterConnectFirst,
                    textAlign: TextAlign.center,
                    style: const TextStyle(
                      fontSize: AppTypography.s14,
                      color: AppColors.textSecondary,
                    ),
                  ),
                ),
              )
            : ListView(
                padding: const EdgeInsets.fromLTRB(20, 16, 20, 24),
                children: [
                  _sessionCard(l10n, deviceName, flow),
                  const SizedBox(height: 16),
                  if (flow.connected)
                    _connectedActions(l10n, flow)
                  else
                    ..._chooseNetwork(l10n, flow),
                  if (flow.error != null) ...[
                    const SizedBox(height: 12),
                    Text(
                      flow.error!,
                      style: const TextStyle(
                        fontSize: AppTypography.s12,
                        color: AppColors.danger,
                      ),
                    ),
                  ],
                ],
              ),
      ),
    );
  }

  Widget _sessionCard(
    AppLocalizations l10n,
    String deviceName,
    WifiRouterOnboarding flow,
  ) {
    final router = flow.router;
    final running = router?.running == true;
    return Container(
      padding: const EdgeInsets.all(16),
      decoration: BoxDecoration(
        color: AppColors.surface,
        borderRadius: AppRadii.br12,
        border: Border.all(color: AppColors.border),
      ),
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.start,
        children: [
          Row(
            children: [
              Icon(Icons.router, color: running ? AppColors.brandPrimary : AppColors.textTertiary, size: 20),
              const SizedBox(width: 8),
              Expanded(
                child: Text(
                  deviceName,
                  style: const TextStyle(
                    fontSize: AppTypography.s16,
                    fontWeight: FontWeight.w600,
                    color: AppColors.textPrimary,
                  ),
                ),
              ),
              if (router != null)
                Text(
                  running ? l10n.connected : l10n.notConnected,
                  style: TextStyle(
                    fontSize: AppTypography.s12,
                    color: running ? AppColors.brandPrimary : AppColors.textTertiary,
                  ),
                ),
            ],
          ),
          const SizedBox(height: 8),
          Text(
            l10n.wifiRouterIntro,
            style: const TextStyle(fontSize: AppTypography.s12, color: AppColors.textSecondary),
          ),
          if (router?.ssid != null) ...[
            const SizedBox(height: 12),
            _row(l10n.wifiRouterSavedNetwork, router!.ssid!),
          ],
          if (running && router?.ip != null) ...[
            const SizedBox(height: 4),
            _row(l10n.wifiRouterAddress, '${router!.ip}:${router.port ?? 8089}'),
          ],
        ],
      ),
    );
  }

  Widget _row(String label, String value) {
    return Row(
      children: [
        SizedBox(
          width: 96,
          child: Text(
            label,
            style: const TextStyle(fontSize: AppTypography.s12, color: AppColors.textTertiary),
          ),
        ),
        Expanded(
          child: Text(
            value,
            style: const TextStyle(fontSize: AppTypography.s12, color: AppColors.textSecondary),
          ),
        ),
      ],
    );
  }

  Widget _connectedActions(AppLocalizations l10n, WifiRouterOnboarding flow) {
    return AppOutlinedPillButton(
      label: flow.busy ? l10n.wifiRouterLeaving : l10n.wifiRouterLeave,
      onPressed: flow.busy ? null : flow.leaveRouter,
    );
  }

  List<Widget> _chooseNetwork(AppLocalizations l10n, WifiRouterOnboarding flow) {
    final primary = Theme.of(context).colorScheme.primary;
    final networks = flow.networks;
    final picked = flow.picked;

    switch (flow.activity) {
      case WifiRouterActivity.scanning:
        return [_working(l10n.wifiRouterScanning)];
      case WifiRouterActivity.joining:
        return [_working(l10n.wifiRouterJoining)];
      case WifiRouterActivity.none:
      case WifiRouterActivity.leaving:
        break;
    }

    final widgets = <Widget>[];
    if (networks.isEmpty) {
      widgets.add(_noteCard(l10n.wifiRouterNoNetworks));
      widgets.add(const SizedBox(height: 16));
      widgets.add(
        AppPrimaryPillButton(
          label: l10n.wifiRouterScan,
          onPressed: flow.busy ? null : flow.rescan,
        ),
      );
      return widgets;
    }

    widgets.add(
      Row(
        children: [
          Expanded(
            child: Text(
              l10n.wifiRouterScan,
              style: const TextStyle(
                fontSize: AppTypography.s14,
                fontWeight: FontWeight.w600,
                color: AppColors.textPrimary,
              ),
            ),
          ),
          TextButton(
            onPressed: flow.busy ? null : flow.rescan,
            child: Text(l10n.wifiRouterRescan),
          ),
        ],
      ),
    );
    widgets.add(
      Container(
        decoration: BoxDecoration(
          color: AppColors.surface,
          borderRadius: AppRadii.br12,
          border: Border.all(color: AppColors.border),
        ),
        clipBehavior: Clip.antiAlias,
        child: Column(
          children: [
            for (var i = 0; i < networks.length; i++) ...[
              if (i > 0) const Divider(height: 1, color: AppColors.border),
              _networkTile(l10n, networks[i], networks[i].ssid == picked?.ssid, primary, flow),
            ],
          ],
        ),
      ),
    );
    widgets.add(const SizedBox(height: 8));
    widgets.add(
      Text(
        l10n.wifiRouter5GHzHint,
        style: const TextStyle(fontSize: AppTypography.s12, color: AppColors.textTertiary),
      ),
    );

    final chosen = picked;
    if (chosen == null) {
      widgets.add(const SizedBox(height: 12));
      widgets.add(
        Text(
          l10n.wifiRouterPickHint,
          style: const TextStyle(fontSize: AppTypography.s12, color: AppColors.textTertiary),
        ),
      );
      return widgets;
    }

    widgets.add(const SizedBox(height: 16));
    if (chosen.needsPassword) {
      widgets.add(
        TextField(
          controller: _password,
          obscureText: true,
          enabled: !flow.busy,
          autocorrect: false,
          enableSuggestions: false,
          onChanged: (_) => _refresh(),
          decoration: InputDecoration(
            hintText: l10n.wifiRouterPassword,
            helperText: l10n.wifiRouterPasswordHint,
          ),
        ),
      );
    } else {
      widgets.add(
        Text(
          l10n.wifiRouterOpen,
          style: const TextStyle(fontSize: AppTypography.s12, color: AppColors.textTertiary),
        ),
      );
      widgets.add(const SizedBox(height: 8));
    }
    widgets.add(const SizedBox(height: 8));
    final passwordOk = !chosen.needsPassword || _password.text.length >= 8;
    widgets.add(
      AppPrimaryPillButton(
        label: l10n.wifiRouterJoin,
        onPressed: flow.busy || !passwordOk ? null : () => flow.joinPicked(_password.text),
      ),
    );
    return widgets;
  }

  Widget _networkTile(
    AppLocalizations l10n,
    WifiNetwork network,
    bool selected,
    Color primary,
    WifiRouterOnboarding flow,
  ) {
    final joinable = network.joinable;
    final band = network.band == '2.4' ? '2.4 GHz' : '${network.band} GHz';
    final detail = joinable
        ? '$band · ${network.rssiDbm} dBm'
        : '$band · ${network.rssiDbm} dBm · ${l10n.wifiRouterNotJoinable}';
    return InkWell(
      onTap: joinable && !flow.busy ? () => flow.pick(network) : null,
      child: Padding(
        padding: const EdgeInsets.symmetric(horizontal: 16, vertical: 12),
        child: Row(
          children: [
            Icon(
              _signalIcon(network.rssiDbm),
              size: 20,
              color: joinable
                  ? (selected ? primary : AppColors.textSecondary)
                  : AppColors.textTertiary,
            ),
            const SizedBox(width: 12),
            Expanded(
              child: Column(
                crossAxisAlignment: CrossAxisAlignment.start,
                children: [
                  Text(
                    network.ssid,
                    maxLines: 1,
                    overflow: TextOverflow.ellipsis,
                    style: TextStyle(
                      fontSize: AppTypography.s14,
                      color: joinable ? AppColors.textPrimary : AppColors.textTertiary,
                      fontWeight: selected ? FontWeight.w600 : FontWeight.w400,
                    ),
                  ),
                  const SizedBox(height: 2),
                  Text(
                    detail,
                    style: const TextStyle(fontSize: AppTypography.s12, color: AppColors.textTertiary),
                  ),
                ],
              ),
            ),
            const SizedBox(width: 8),
            Icon(
              network.needsPassword ? Icons.lock : Icons.lock_open,
              size: 16,
              color: AppColors.textTertiary,
            ),
            if (selected) ...[
              const SizedBox(width: 8),
              Icon(Icons.check_circle, size: 20, color: primary),
            ],
          ],
        ),
      ),
    );
  }

  Widget _working(String text) {
    return Container(
      padding: const EdgeInsets.all(16),
      decoration: BoxDecoration(
        color: AppColors.surface,
        borderRadius: AppRadii.br12,
        border: Border.all(color: AppColors.border),
      ),
      child: Row(
        children: [
          const SizedBox(
            width: 18,
            height: 18,
            child: CircularProgressIndicator(strokeWidth: 2),
          ),
          const SizedBox(width: 10),
          Expanded(
            child: Text(
              text,
              style: const TextStyle(fontSize: AppTypography.s14, color: AppColors.textSecondary),
            ),
          ),
        ],
      ),
    );
  }

  Widget _noteCard(String text) {
    return Container(
      width: double.infinity,
      padding: const EdgeInsets.all(16),
      decoration: BoxDecoration(
        color: AppColors.surface,
        borderRadius: AppRadii.br12,
        border: Border.all(color: AppColors.border),
      ),
      child: Text(
        text,
        style: const TextStyle(fontSize: AppTypography.s14, color: AppColors.textSecondary),
      ),
    );
  }

  static IconData _signalIcon(int rssiDbm) {
    if (rssiDbm >= -55) return Icons.network_wifi;
    if (rssiDbm >= -75) return Icons.network_wifi_3_bar;
    return Icons.network_wifi_1_bar;
  }
}
