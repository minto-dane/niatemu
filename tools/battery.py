import subprocess, sys, time
tests = """gui_color_scheme gui_command_output gui_desktop_notification gui_font_zoom gui_fullscreen gui_hamburger_menu gui_history gui_image_large gui_image_protocol gui_key_encoding gui_keybindings gui_multi_window gui_opacity gui_paste_confirm gui_quake_toggle gui_remote_control gui_scrollback_export gui_scrollback_pager gui_search_navigation gui_selection_clicks gui_session gui_settings_overlay gui_split_panes gui_split_workspace gui_tab_attention gui_tab_detach gui_tab_drag gui_tab_drag_detach gui_tab_merge gui_tab_reopen gui_tabs gui_url_hints gui_url_hints_plaintext gui_vi gui_workspace_autosave""".split()
# skip wayland-only ime test on x11 battery
binary = sys.argv[1]
results = {}
for t in tests:
    try:
        r = subprocess.run(["python3", f"tests/{t}.py", binary], stdout=subprocess.DEVNULL,
                           stderr=subprocess.DEVNULL, timeout=180)
        results[t] = "PASS" if r.returncode == 0 else "FAIL"
    except subprocess.TimeoutExpired:
        results[t] = "TIMEOUT"
    except Exception as e:
        results[t] = "ERR"
    print(f"{t}: {results[t]}", flush=True)
print("==SUMMARY==")
fails = [t for t, r in results.items() if r != "PASS"]
print(f"{len(tests)-len(fails)}/{len(tests)} pass; fails: {fails}")
