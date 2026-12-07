# prehook_scripts.gd -- run by tools/build_payload.sh inside the upstream
# project, after the import passes and before the export:
#
#   godot --headless --path <project> -s res://prehook_scripts.gd
#
# Rewrites every game script (everything outside addons/ and mods-unpacked/)
# with the Godot Mod Loader's hook wrappers, the same rewrite its export plugin
# does. The Switch pack ships scripts as binary tokens for fast loading; the
# export plugin's rewritten text never reaches those tokens, and tokens leave
# the runtime hook packer no source to rewrite, so hook-based mods would load
# but do nothing. Hooking the source before the export puts the hooks in the
# tokens. Prints "PREHOOK: ..." and exits non-zero if any script can't be
# loaded or written.
# MIT license; see LICENSE.

extends SceneTree

const SKIP_DIRS := ["res://addons", "res://mods-unpacked", "res://.godot"]
const PREPROCESSOR := "res://addons/mod_loader/internal/mod_hook_preprocessor.gd"


# _initialize, not _init: with -s this script is compiled before the project's
# autoloads (Global, ModLoaderStore, ...) are registered, and the game scripts
# and the preprocessor only compile once they are. For the same reason the
# preprocessor is loaded by path here instead of being named as a class.
func _initialize() -> void:
	var pre = load(PREPROCESSOR).new()
	pre.process_begin()

	var paths: Array[String] = []
	_collect("res://", paths)

	var hooked := 0
	var failed := 0
	var unloadable := 0
	for path in paths:
		var script := load(path) as GDScript
		if script == null or script.source_code.is_empty():
			printerr("PREHOOK: cannot load %s, left unhooked" % path)
			unloadable += 1
			continue
		# true: guard each hook with _ModLoaderHooks.any_mod_hooked, as the
		# export plugin does, so the game pays almost nothing without mods
		var out: String = pre.process_script(path, true)
		if out.is_empty() or out == script.source_code:
			continue
		var f := FileAccess.open(path, FileAccess.WRITE)
		if f == null:
			printerr("PREHOOK: cannot write %s (%s)" % [path, error_string(FileAccess.get_open_error())])
			failed += 1
			continue
		f.store_string(out)
		f.close()
		hooked += 1

	print("PREHOOK: hooked %d of %d scripts, %d could not be loaded, %d failed" % [hooked, paths.size(), unloadable, failed])
	quit(1 if failed > 0 or unloadable > 0 or hooked == 0 else 0)


func _collect(dir: String, out: Array[String]) -> void:
	for sub in DirAccess.get_directories_at(dir):
		var p := dir.path_join(sub)
		if sub.begins_with(".") or p in SKIP_DIRS:
			continue
		_collect(p, out)
	for file in DirAccess.get_files_at(dir):
		if file.get_extension() == "gd" and file != "prehook_scripts.gd":
			out.append(dir.path_join(file))
