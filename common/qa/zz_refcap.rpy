# Reference-frame capture mod. Installed ONLY into a disposable copy of the game (~/c09ref), never the original.
#   C09_LABEL=scene_0002 C09_TIMES=0.15,1.5,5 C09_OUT=/path  renpy.sh ~/c09ref
# Jumps straight to C09_LABEL (skipping splash/menu) and saves a screenshot each time the `vo` channel
# position passes one of C09_TIMES. File names carry the exact vo position at capture, so the port can be
# rendered at precisely the same moment. Quits after the last time.
#   C09_CLOCK=scene  times count from the start of the label instead (files are named ref_<label>_s<time>.png). Use it for
# a scene's opening: before the voice starts there is no `vo` position, so the default mode can't see it.

init 1000 python:
    import os
    import time
    config.save_directory = "c09-refcap"   # keep the user's real saves/persistent data untouched
    config.label_overrides["splashscreen"] = "refcap_start"
    preferences.fullscreen = False

    _refcap_times = sorted(float(x) for x in os.environ.get("C09_TIMES", "1").split(","))
    _refcap_out = os.environ.get("C09_OUT", os.path.expanduser("~/c09ref_frames"))
    _refcap_label = os.environ.get("C09_LABEL", "scene_0002")
    _refcap_state = {"i": 0, "t0": None, "go": False}
    _refcap_scene = os.environ.get("C09_CLOCK", "vo") == "scene"

    def _refcap_tick():
        st = _refcap_state
        if _refcap_screen:
            return
        if st["i"] >= len(_refcap_times):
            return
        if _refcap_scene:
            if not st["go"]:
                return
            if st["t0"] is None:  # the label's first interaction: loading its pictures is not part of the scene
                st["t0"] = time.time()
            pos = time.time() - st["t0"]
        else:
            pos = renpy.music.get_pos("vo")
        if pos is None:
            return
        if pos >= _refcap_times[st["i"]]:
            if not os.path.isdir(_refcap_out):
                os.makedirs(_refcap_out)
            renpy.screenshot(os.path.join(_refcap_out, "ref_%s_%s%07.3f.png" % (_refcap_label, "s" if _refcap_scene else "", pos)))
            st["i"] += 1
            if st["i"] >= len(_refcap_times):
                renpy.quit()

    config.periodic_callbacks.append(_refcap_tick)

    # Screen mode: C09_SCREEN=main|tracker|pause [C09_ENDINGS=end_0039,end_0063] -> ref_screen_<name>.png after 3 s
    _refcap_screen = os.environ.get("C09_SCREEN", "")
    _refcap_t0 = [None]

    def _refcap_screen_tick():
        if not _refcap_screen:
            return
        if _refcap_t0[0] is None:
            _refcap_t0[0] = time.time()
        el = time.time() - _refcap_t0[0]
        if _refcap_screen == "pause" and el > 4 and not renpy.get_screen("pause_menu"):
            renpy.show_screen("pause_menu")
            renpy.restart_interaction()
        if el > (7 if _refcap_screen == "pause" else 3):
            if not os.path.isdir(_refcap_out):
                os.makedirs(_refcap_out)
            renpy.screenshot(os.path.join(_refcap_out, "ref_screen_%s.png" % _refcap_screen))
            renpy.quit()

    config.periodic_callbacks.append(_refcap_screen_tick)

label refcap_start:
    if _refcap_screen:
        $ persistent.endings = [e for e in os.environ.get("C09_ENDINGS", "").split(",") if e]
        $ persistent.new_ending = False
        $ persistent.seen_tip = True
        if _refcap_screen == "tracker":
            call screen ending_tracker_screen
        if _refcap_screen == "pause":
            $ renpy.jump("scene_0002")
        return
    if os.environ.get("C09_WINDOWSHOW"):
        window show
    $ _refcap_state["go"] = True
    $ renpy.jump(_refcap_label)
