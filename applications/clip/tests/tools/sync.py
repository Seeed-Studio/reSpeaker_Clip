#!/usr/bin/env python3
"""
reSpeaker Clip Sync Tool

Sync/Download files from the device using the clip library.

Usage:
    python tools/sync.py [--device MAC_ADDRESS] [--session SESSION_ID] [--all-sessions]
"""

import asyncio
import sys
import time
import threading
from pathlib import Path

# Add parent directory to path for imports
sys.path.insert(0, str(Path(__file__).parent.parent))

from clip import ClipDevice, SessionSync, ClipCommands
from clip.codec import convert_to_ogg_opus
from clip.utils import format_bytes, format_duration, format_speed

try:
    from tqdm import tqdm
    from tqdm.utils import _screen_shape_wrapper
    HAS_TQDM = True
except ImportError:
    HAS_TQDM = False


async def main():
    import argparse
    parser = argparse.ArgumentParser(
        description="reSpeaker Clip Sync Tool",
        formatter_class=argparse.RawDescriptionHelpFormatter,
        epilog="""
Examples:
  # Sync latest session (auto-detect if recording)
  python tools/sync.py

  # Sync specific session
  python tools/sync.py --session 20240101120000

  # Force re-sync from beginning (ignore synced status)
  python tools/sync.py --session 20240101120000 --resync

  # Sync all sessions
  python tools/sync.py --all-sessions

  # Show status only
  python tools/sync.py --status
        """
    )

    parser.add_argument("--device", "-d", help="Device MAC address")
    parser.add_argument("--session", "-s", help="Specific session to sync")
    parser.add_argument("--file", "-f", help="Start from specific file (e.g., 0015.opus)")
    parser.add_argument("--all-sessions", "-a", action="store_true",
                       help="Sync all sessions from device")
    parser.add_argument("--status", action="store_true", help="Show status and exit")
    parser.add_argument("--convert-ogg", action="store_true",
                       help="Convert existing .opus files to .ogg format (no device connection needed)")
    parser.add_argument("--output", "-o", type=Path, default=Path("recordings"),
                       help="Output directory (default: recordings/)")
    parser.add_argument("--delete", action="store_true",
                       help="Delete sessions from device after sync")
    parser.add_argument("--resync", "-r", action="store_true",
                       help="Force re-sync from beginning (ignore synced status)")
    parser.add_argument("--oneshot", action="store_true",
                       help="One-shot mode: exit when no new files")

    args = parser.parse_args()

    # Handle --convert-ogg (no device connection needed)
    if args.convert_ogg:
        print("=" * 60)
        print("Convert OGG Opus")
        print("=" * 60)

        output_dir = args.output
        if not output_dir.exists():
            print(f"Error: Output directory not found: {output_dir}")
            return 1

        # Find all device directories
        device_dirs = [d for d in output_dir.iterdir() if d.is_dir()]

        if not device_dirs:
            print(f"No device directories found in {output_dir}")
            return 0

        total_converted = 0
        total_failed = 0

        for device_dir in sorted(device_dirs):
            print(f"\nDevice: {device_dir.name}")

            # Find all session directories
            session_dirs = [d for d in device_dir.iterdir() if d.is_dir()]

            for session_dir in sorted(session_dirs):
                session_id = session_dir.name
                merged_path = session_dir / f"{session_id}.opus"
                ogg_path = session_dir / f"{session_id}.ogg"

                # Skip if OGG already exists
                if ogg_path.exists():
                    continue

                # Check if merged .opus exists
                if not merged_path.exists():
                    continue

                print(f"  {session_id}: ", end="", flush=True)

                # Try to get audio format from session.json
                session_json_path = session_dir / "session.json"
                channels = 1
                sample_rate = 16000

                if session_json_path.exists():
                    try:
                        import json
                        with open(session_json_path) as f:
                            session_data = json.load(f)
                            channels = session_data.get("channels", 1)
                            sample_rate = session_data.get("sample_rate", 16000)
                    except Exception:
                        pass

                # Convert to OGG
                if convert_to_ogg_opus(merged_path, ogg_path, sample_rate=sample_rate, channels=channels):
                    print(" OK")
                    total_converted += 1
                else:
                    print(" Failed")
                    total_failed += 1

        print("\n" + "=" * 60)
        print("Summary")
        print("=" * 60)
        print(f"  Converted: {total_converted}")
        print(f"  Failed: {total_failed}")

        return 0 if total_failed == 0 else 1

    # Create device
    print("Connecting to device...")
    device = ClipDevice(address=args.device)

    try:
        await device.connect()

        # Print device name
        device_dir_name = "Unknown_Device"
        if hasattr(device, '_client') and hasattr(device._client, '_ble_device'):
            device_name = device._client._ble_device.name
            print(f"Device: {device_name}")
            # Sanitize device name for filesystem use
            device_dir_name = device_name.replace(' ', '_')
            device_dir_name = ''.join(c for c in device_dir_name if c.isalnum() or c in '_.-')
            print(f"Device directory: {device_dir_name}")

        # Create sync handler
        sync = SessionSync(device)

        # Show status
        if args.status:
            cmds = ClipCommands(device)

            state = await cmds.get_state()
            print(f"\nDevice Status:")
            print(f"  State: {state.state}")
            print(f"  Battery: {state.battery}%")
            print(f"  Mode: {state.mode}")
            print(f"  Bitrate: {state.bitrate}")

            sessions = await cmds.list_all_sessions()
            print(f"\nSessions: {len(sessions)}")
            for s in sessions:
                print(f"  - {s.id}: {s.files} files, {format_bytes(s.size)}")
            return 0

        # Sync all sessions
        if args.all_sessions:
            print("\n" + "=" * 60)
            print("Sync All Sessions")
            print("=" * 60)

            # First, list all sessions
            cmds = ClipCommands(device)
            sessions = await cmds.list_all_sessions()

            print(f"\nFound {len(sessions)} session(s) on device:")
            for s in sessions:
                print(f"  - {s.id}: {s.files} files, {format_bytes(s.size)}")

            # Get sync status for each session
            print(f"\nSync status:")
            for s in sessions:
                try:
                    session_info = await cmds.get_session_info(s.id)
                    if session_info.synced_files > 0 and session_info.synced_files < session_info.files:
                        next_file = session_info.synced_files + 1
                        print(f"  {s.id}: Resuming from {next_file:04d}.opus ({session_info.synced_files}/{session_info.files} synced)")
                    elif session_info.synced_files >= session_info.files:
                        print(f"  {s.id}: Already synced ({session_info.files} files)")
                    else:
                        print(f"  {s.id}: Starting sync ({session_info.files} files)")
                except Exception:
                    print(f"  {s.id}: Starting sync ({s.files} files)")

            print(f"\nStarting sync... (Press 'c' to cancel)")

            # Key monitor for all-sessions mode
            all_cancel = threading.Event()

            def _all_key_monitor():
                if not sys.stdin.isatty():
                    return
                try:
                    import msvcrt
                    while not all_cancel.is_set():
                        if msvcrt.kbhit():
                            ch = msvcrt.getch().decode('utf-8', errors='replace')
                            if ch == 'c':
                                all_cancel.set()
                                break
                        import time as _time; _time.sleep(0.1)
                except ImportError:
                    import tty, termios
                    fd = sys.stdin.fileno()
                    old = termios.tcgetattr(fd)
                    try:
                        tty.setcbreak(fd)
                        while not all_cancel.is_set():
                            try:
                                ch = sys.stdin.read(1)
                                if ch == 'c':
                                    all_cancel.set()
                                    break
                            except Exception:
                                break
                    finally:
                        termios.tcsetattr(fd, termios.TCSADRAIN, old)

            _all_key_thread = threading.Thread(target=_all_key_monitor, daemon=True)
            _all_key_thread.start()

            # Sync sessions one by one with individual progress bars
            results = []
            for idx, session in enumerate(sessions, 1):
                print(f"\n[{idx}/{len(sessions)}] Syncing: {session.id}")

                # Get session info for this session
                try:
                    session_info = await cmds.get_session_info(session.id)
                    session_total_size = session_info.size
                    session_total_files = session_info.files
                except Exception:
                    session_total_size = None
                    session_total_files = session.files

                # Create progress bar for this session
                session_pbar = None
                last_callback_size = 0

                if HAS_TQDM:
                    try:
                        import colorama
                        colorama.init()
                    except ImportError:
                        pass
                    session_pbar = tqdm(
                        total=session_total_size,
                        unit="B",
                        unit_scale=True,
                        unit_divisor=1024,
                        desc=f"[{session.id[:8]}]",
                        leave=False,
                        ncols=80,
                    )

                def session_progress_callback(filename: str, file_count: int, total_size: int):
                    nonlocal last_callback_size

                    if session_pbar is not None:
                        # Detect new session (total reset)
                        if total_size < last_callback_size:
                            last_callback_size = 0

                        delta = total_size - last_callback_size
                        if delta > 0:
                            session_pbar.update(delta)
                            last_callback_size = total_size

                        session_pbar.set_description(f"[{file_count:2d}] {filename[:8]}", refresh=True)
                    else:
                        print(f"  [{file_count:3d}] {filename}: {format_bytes(total_size)}")

                session_dir = args.output / device_dir_name / session.id
                sync_task = asyncio.create_task(
                    sync.sync(
                        session.id,
                        session_dir,
                        delete_after=args.delete,
                        continuous=False,
                        force=args.resync,
                        progress_callback=session_progress_callback,
                    )
                )
                result = None
                while not sync_task.done():
                    if all_cancel.is_set():
                        print(f"\n  Canceling transfer...")
                        try:
                            await sync.cancel()
                        except Exception:
                            pass
                        break
                    await asyncio.sleep(0.2)
                try:
                    if sync_task.done():
                        result = sync_task.result()
                except Exception:
                    result = None
                if all_cancel.is_set():
                    break
                if result:
                    results.append(result)

                if session_pbar is not None:
                    session_pbar.close()

                # Convert to OGG Opus immediately after session completes
                if result.get("file_count", 0) > 0:
                    merged_path = session_dir / f"{session.id}.opus"

                    if merged_path.exists() and merged_path.stat().st_size > 0:
                        # Use audio format from result (fetched before session deletion)
                        # Fallback to local session.json if device returned 0 (race condition)
                        channels = result.get("channels") or 1
                        sample_rate = result.get("sample_rate") or 16000

                        # Try local session.json as authoritative source
                        local_json = session_dir / "session.json"
                        if local_json.exists():
                            try:
                                import json
                                with open(local_json) as f:
                                    meta = json.load(f)
                                if channels <= 0 or channels is None:
                                    channels = meta.get("channels", 1)
                                if sample_rate <= 0 or sample_rate is None:
                                    sample_rate = meta.get("sample_rate", 16000)
                            except Exception:
                                pass

                        ch_str = "stereo" if channels == 2 else "mono"
                        ogg_path = session_dir / f"{session.id}.ogg"
                        print(f"  Converting to OGG ({ch_str}, {sample_rate//1000}kHz)...", end="", flush=True)
                        if convert_to_ogg_opus(merged_path, ogg_path, sample_rate=sample_rate, channels=channels):
                            print(" OK")
                        else:
                            print(" Failed")
                    else:
                        print(f"  No merged file found")
                else:
                    print(f"  No files synced")

            print("\n" + "=" * 60)
            print("Summary")
            print("=" * 60)

            success = sum(1 for r in results if r.get("file_count", 0) > 0)
            failed = len(results) - success

            print(f"  Total: {len(results)}")
            print(f"  Success: {success}")
            print(f"  Failed: {failed}")

            return 0 if failed == 0 else 1

        # Sync single session
        session_id = args.session
        continuous = not args.oneshot
        sync_stats = {'file_count': 0, 'total_bytes': 0, 'last_filename': ''}

        # Auto-detect session if not specified
        if not session_id:
            cmds = ClipCommands(device)

            state = await cmds.get_state()

            if state.state == "RECORDING":
                print("\nDevice is recording, getting current session...")
                sessions = await cmds.list_sessions()
                if sessions:
                    session_id = sessions[-1].id  # Latest
                    print(f"  Session: {session_id}")
                    print(f"  Using continuous mode")
                    continuous = True
                else:
                    print("No sessions found")
                    return 1
            else:
                print("\nDevice is not recording")
                sessions = await cmds.list_sessions()
                if sessions:
                    session_id = sessions[-1].id  # Latest
                    print(f"  Session: {session_id}")
                    print(f"  Using oneshot mode")
                    continuous = False
                else:
                    print("No sessions to sync")
                    return 1

        # Sync the session
        print("\n" + "=" * 60)
        print(f"Sync Session: {session_id}")

        # Get session info for total size
        session_total_size = None
        session_total_files = None
        try:
            session_info = await cmds.get_session_info(session_id)
            session_total_size = session_info.size
            session_total_files = session_info.files
            print(f"  Files: {session_total_files}, Size: {format_bytes(session_total_size)}")
        except Exception:
            print("  (Could not get session info)")

        if continuous:
            print("  (Recording in progress - will sync files as they are created)")
        else:
            print("  (Waiting for files to transfer...)")
        print("  Press 'c' to cancel, Ctrl+C to stop")
        if HAS_TQDM:
            print("  (Progress bar with transfer rate)")
        else:
            print("  (Install tqdm for better progress: pip install tqdm)")
        print("=" * 60)

        sync_start = time.time()
        stop_event = asyncio.Event()
        cancel_by_key = False  # Track if cancel was triggered by 'c' key

        def signal_handler(sig, frame):
            print("\n\nStopping...")
            stop_event.set()

        try:
            import signal
            signal.signal(signal.SIGINT, signal_handler)
        except ValueError:
            pass

        # Key monitor: press 'c' to cancel transfer
        loop = asyncio.get_running_loop()

        def _key_monitor():
            nonlocal cancel_by_key
            if not sys.stdin.isatty():
                return
            try:
                import msvcrt
                # Windows
                while not stop_event.is_set():
                    if msvcrt.kbhit():
                        ch = msvcrt.getch().decode('utf-8', errors='replace')
                        if ch == 'c':
                            cancel_by_key = True
                            loop.call_soon_threadsafe(stop_event.set)
                            break
                    import time as _time; _time.sleep(0.1)
            except ImportError:
                # Linux/Mac
                import tty, termios
                fd = sys.stdin.fileno()
                old = termios.tcgetattr(fd)
                try:
                    tty.setcbreak(fd)
                    while not stop_event.is_set():
                        try:
                            ch = sys.stdin.read(1)
                            if ch == 'c':
                                cancel_by_key = True
                                loop.call_soon_threadsafe(stop_event.set)
                                break
                        except Exception:
                            break
                finally:
                    termios.tcsetattr(fd, termios.TCSADRAIN, old)

        key_thread = threading.Thread(target=_key_monitor, daemon=True)
        key_thread.start()

        # tqdm progress bar (if available)
        pbar = None
        if HAS_TQDM:
            try:
                # Try to import colorama for Windows compatibility
                import colorama
                colorama.init()
            except ImportError:
                pass

            pbar = tqdm(
                total=session_total_size,  # Use session total size
                unit="B",
                unit_scale=True,
                unit_divisor=1024,
                desc="Sync",
                leave=False,
                ncols=80,
                colour='green',
                disable=False,
                file=sys.stdout,  # Explicitly use stdout
            )
        else:
            # Fallback: show initial message
            print(f"  Syncing... (waiting for first file)")

        # Update progress callback to use tqdm
        last_total = 0
        callback_count = 0
        last_shown_pbar = 0.0  # Track last time we updated tqdm

        def update_progress(filename: str, file_count: int, total_size: int):
            nonlocal last_total, callback_count, last_shown_pbar
            callback_count += 1
            sync_stats['last_filename'] = filename
            sync_stats['file_count'] = file_count
            sync_stats['total_bytes'] = total_size

            # Debug: print first few calls to verify callback is working
            if callback_count <= 3:
                print(f"  DEBUG: Callback #{callback_count}: {filename}, {file_count} files, {format_bytes(total_size)}")

            if pbar is not None:
                # Update description with current filename
                desc = f"{filename[:10]:<10} [{file_count:3d}]"
                try:
                    pbar.set_description(desc, refresh=True)
                    # Update progress with delta
                    delta = total_size - last_total
                    if delta > 0:
                        pbar.update(delta)
                        last_total = total_size
                        last_shown_pbar = time.time()  # Mark last update time
                except Exception as e:
                    # If tqdm fails, fallback to print
                    print(f"  [{file_count:3d}] {filename}: {format_bytes(total_size)} (tqdm error: {e})")
            else:
                # Fallback: print progress
                print(f"  [{file_count:3d}] {filename}: {format_bytes(total_size)}")

        # Create sync task
        sync_task = asyncio.create_task(
            sync.sync(
                session_id,
                args.output / device_dir_name / session_id,
                delete_after=args.delete,
                continuous=continuous,
                force=args.resync,
                progress_callback=update_progress,
                start_file=args.file,
            )
        )

        # Show progress while syncing
        last_count = 0
        last_shown = 0.0
        no_progress_count = 0
        last_pbar_update = 0  # Track last tqdm update for real-time progress

        while not sync_task.done():
            try:
                await asyncio.wait_for(stop_event.wait(), timeout=0.1)
                # User pressed 'c' or Ctrl+C
                if pbar is not None:
                    pbar.close()
                if cancel_by_key:
                    print("\nCanceling transfer...")
                else:
                    print("\nStopping sync...")
                await sync.cancel()
                break
            except asyncio.TimeoutError:
                pass

            elapsed = time.time() - sync_start

            # Real-time progress update: poll device for current transfer progress
            if pbar is not None:
                progress = device.get_transfer_progress()
                current_total = progress["completed_bytes"] + progress["current_file_bytes"]

                # Update tqdm if there's new data (updates every 0.5s for smoother display)
                if current_total > last_pbar_update and time.time() - last_shown_pbar > 0.5:
                    last_shown = time.time()  # Reset no-progress timer
                    delta = current_total - last_total
                    if delta > 0:
                        # Update description with current file being received
                        current_filename = progress["current_filename"] or "waiting"
                        desc = f"{current_filename[:10]:<10} [{progress['total_files']:3d}]"
                        try:
                            pbar.set_description(desc, refresh=True)
                            pbar.update(delta)
                            last_total = current_total
                            last_shown_pbar = time.time()
                        except Exception as e:
                            # tqdm update failed, skip
                            pass
                    last_pbar_update = current_total

            # Fallback: show progress without tqdm every 3 seconds
            if not HAS_TQDM and elapsed - last_shown > 3.0 and sync_stats['file_count'] > 0:
                speed = sync_stats['total_bytes'] / elapsed if elapsed > 0 else 0
                print(f"  Progress: {sync_stats['last_filename']} ({sync_stats['file_count']} files, "
                      f"{format_bytes(sync_stats['total_bytes'])}, {format_speed(speed)})")
                last_count = sync_stats['file_count']
                last_shown = elapsed
                no_progress_count = 0

            # Check for no progress (60 seconds without new files)
            if sync_stats['file_count'] > 0 and elapsed - last_shown > 60:
                no_progress_count += 1
                if no_progress_count >= 2:  # 120 seconds with no progress
                    if pbar is not None:
                        pbar.close()
                    print(f"\nNo new files for 2 minutes, assuming transfer complete")
                    await sync.cancel()
                    break
            elif sync_stats['file_count'] == 0 and elapsed > 120:
                # No files at all after 2 minutes - something wrong
                if pbar is not None:
                    pbar.close()
                print(f"\nNo files received after 2 minutes, aborting")
                await sync.cancel()
                break

        # Close progress bar
        if pbar is not None:
            pbar.close()

        # Get result (handle TransferError gracefully)
        try:
            result = await sync_task
        except Exception as e:
            # Check if it's just a canceled transfer
            if "canceled" in str(e).lower() or "cancel" in str(e).lower():
                # User canceled or timeout - get partial results from filesystem
                print(f"\nSync was stopped ({type(e).__name__})")

                # Check what we actually got
                output_path = args.output / device_dir_name / session_id
                if output_path.exists():
                    files = list(output_path.glob("*.opus"))
                    merged_file = output_path / f"{session_id}.opus"

                    result = {
                        'session_id': session_id,
                        'file_count': len([f for f in files if f.name != f"{session_id}.opus"]),
                        'total_size': sum(f.stat().st_size for f in files),
                    }
                    if merged_file.exists():
                        result['merged_file'] = str(merged_file)
                else:
                    print("No files received")
                    return 1
            else:
                print(f"\nSync error: {e}")
                import traceback
                traceback.print_exc()
                return 1

        # Show results
        elapsed = time.time() - sync_start
        avg_speed = result.get('total_size', 0) / elapsed if elapsed > 0 else 0

        print("\n" + "=" * 60)
        print("Sync Complete!")
        print("=" * 60)
        print(f"  Session: {result['session_id']}")
        print(f"  Files: {result.get('file_count', 0)}")
        print(f"  Total: {format_bytes(result.get('total_size', 0))}")
        print(f"  Avg speed: {format_speed(avg_speed)}")

        # Show bookmarks
        bookmarks = result.get('bookmarks', [])
        if bookmarks:
            print(f"  Bookmarks: {len(bookmarks)}")
            for bm in bookmarks[:3]:  # Show first 3
                print(f"    {bm.offset}s")
            if len(bookmarks) > 3:
                print(f"    ... and {len(bookmarks) - 3} more")
            print(f"  Saved: {result.get('bookmarks_path', 'bookmarks.json')}")

        merged_path = None

        # Check if merged file exists in result
        if result.get('merged_file'):
            merged_path = Path(result['merged_file'])
            print(f"  Merged: {merged_path}")
        else:
            # Fallback: check if merged file exists locally
            potential_merged = args.output / device_dir_name / session_id / f"{session_id}.opus"
            if potential_merged.exists():
                merged_path = potential_merged
                print(f"  Merged: {merged_path}")

        # Convert to OGG Opus format
        if merged_path and merged_path.exists() and merged_path.stat().st_size > 0:
            # Use audio format from result (fetched before session deletion)
            # Fallback to local session.json if device returned 0 (race condition)
            channels = result.get("channels") or 1
            sample_rate = result.get("sample_rate") or 16000

            # Try local session.json as authoritative source
            local_json = merged_path.parent / "session.json"
            if local_json.exists():
                try:
                    import json
                    with open(local_json) as f:
                        meta = json.load(f)
                    if channels <= 0 or channels is None:
                        channels = meta.get("channels", 1)
                    if sample_rate <= 0 or sample_rate is None:
                        sample_rate = meta.get("sample_rate", 16000)
                except Exception:
                    pass

            ch_str = "stereo" if channels == 2 else "mono"
            print(f"\nConverting to OGG Opus ({ch_str}, {sample_rate//1000}kHz)...")
            ogg_path = merged_path.parent / f"{session_id}.ogg"
            convert_to_ogg_opus(merged_path, ogg_path, sample_rate=sample_rate, channels=channels)

        print(f"  Location: {args.output / device_dir_name / session_id}")
        print("=" * 60)

        return 0

    except KeyboardInterrupt:
        print("\nInterrupted, stopping transfer...")
        try:
            await device.send_command("CANCEL")
        except Exception:
            pass
        return 130
    except Exception as e:
        print(f"\nError: {e}")
        import traceback
        traceback.print_exc()
        return 1
    finally:
        await device.disconnect()


if __name__ == "__main__":
    sys.exit(asyncio.run(main()))
