extends SceneTree

## Headless-style capture for the neutral same-scene benchmark.
##
## Loads neutral-scene.gltf through GLTFDocument, applies the sky/tonemap values from
## scene.json, waits for temporal state to settle, and writes a 1280x720 PNG.
## Godot needs a real rendering device for this, so run it without --headless.
##
## User args (after `--`):
##   --out PATH        PNG output path (default res://capture-godot.png)
##   --width N         viewport width (default from project.godot, 1280)
##   --height N        viewport height (default 720)
##   --frames N        frames to render before capturing (default 60)
##   --scene PATH      glTF path (default res://neutral-scene.gltf)
##   --config PATH     scene.json path (default res://scene.json)

var _out := "res://capture-godot.png"
var _scene_path := "res://neutral-scene.gltf"
var _config_path := "res://scene.json"
var _width := 1280
var _height := 720
var _settle_frames := 60
var _frame := 0
var _captured := false


func _initialize() -> void:
	var args := OS.get_cmdline_user_args()
	var index := 0
	while index < args.size():
		var key := args[index]
		if index + 1 < args.size():
			var value := args[index + 1]
			match key:
				"--out":
					_out = value
					index += 1
				"--width":
					_width = int(value)
					index += 1
				"--height":
					_height = int(value)
					index += 1
				"--frames":
					_settle_frames = int(value)
					index += 1
				"--scene":
					_scene_path = value
					index += 1
				"--config":
					_config_path = value
					index += 1
		index += 1

	var config := _read_json(_config_path)
	if config.is_empty():
		push_error("same-scene: could not read %s" % _config_path)
		quit(2)
		return

	var document := GLTFDocument.new()
	var state := GLTFState.new()
	var error := document.append_from_file(_scene_path, state)
	if error != OK:
		push_error("same-scene: append_from_file(%s) failed with %d" % [_scene_path, error])
		quit(2)
		return
	var scene := document.generate_scene(state)
	if scene == null:
		push_error("same-scene: generate_scene returned null")
		quit(2)
		return
	root.add_child(scene)

	var camera := _find_first(scene, "Camera3D") as Camera3D
	if camera == null:
		push_error("same-scene: glTF has no Camera3D")
		quit(2)
		return
	camera.current = true
	camera.fov = float(config["camera"]["fov_y_degrees"])
	camera.near = float(config["camera"]["near"])
	camera.far = float(config["camera"]["far"])

	var light := _find_first(scene, "DirectionalLight3D") as DirectionalLight3D
	if light != null:
		light.shadow_enabled = true
		light.directional_shadow_mode = DirectionalLight3D.SHADOW_PARALLEL_4_SPLITS
		light.directional_shadow_max_distance = 120.0

	root.add_child(_make_environment(config))

	root.size = Vector2i(_width, _height)


func _make_environment(config: Dictionary) -> WorldEnvironment:
	var environment := Environment.new()
	var sky_config: Dictionary = config["sky"]
	var tonemap: Dictionary = config["tonemap"]

	var sky_material := ProceduralSkyMaterial.new()
	sky_material.sky_top_color = _color(sky_config["top_color"])
	sky_material.sky_horizon_color = _color(sky_config["horizon_color"])
	sky_material.ground_bottom_color = _color(sky_config["ground_bottom_color"])
	sky_material.ground_horizon_color = _color(sky_config["ground_horizon_color"])
	sky_material.sun_angle_max = float(sky_config["sun_angle_max_degrees"])
	sky_material.sun_curve = float(sky_config["sun_curve"])
	sky_material.energy_multiplier = 1.0

	var sky := Sky.new()
	sky.sky_material = sky_material
	environment.background_mode = Environment.BG_SKY
	environment.sky = sky
	environment.ambient_light_source = Environment.AMBIENT_SOURCE_SKY
	environment.ambient_light_sky_contribution = 1.0
	environment.ambient_light_energy = 1.0
	environment.reflected_light_source = Environment.REFLECTION_SOURCE_SKY

	environment.tonemap_mode = Environment.TONE_MAPPER_ACES
	# Godot's ACES path scales the tonemapper input by 1.8 to match its linear tonemapper's
	# apparent brightness (Environment.xml "tonemap_exposure"). Divide it out so the exposure
	# computed by export_scene.py is the actual input scale.
	environment.tonemap_exposure = float(tonemap["exposure"]) / 1.8
	environment.tonemap_white = float(tonemap["white_point"])

	environment.glow_enabled = false
	environment.ssao_enabled = false
	environment.ssr_enabled = false
	environment.fog_enabled = false
	environment.volumetric_fog_enabled = false

	var node := WorldEnvironment.new()
	node.environment = environment
	return node


func _process(_delta: float) -> bool:
	if _captured:
		return true
	_frame += 1
	if _frame <= _settle_frames:
		return false
	_captured = true
	_capture()
	return false


func _capture() -> void:
	await RenderingServer.frame_post_draw
	var image := root.get_texture().get_image()
	if image == null:
		push_error("same-scene: root viewport has no image")
		quit(2)
		return
	var error := image.save_png(_out)
	if error != OK:
		push_error("same-scene: save_png(%s) failed with %d" % [_out, error])
		quit(2)
		return
	print("same-scene: wrote %s (%dx%d) after %d frames" % [_out, image.get_width(), image.get_height(), _frame])
	quit(0)


func _find_first(node: Node, type_name: String) -> Node:
	if node.is_class(type_name):
		return node
	for child in node.get_children():
		var found := _find_first(child, type_name)
		if found != null:
			return found
	return null


func _read_json(path: String) -> Dictionary:
	if not FileAccess.file_exists(path):
		return {}
	var text := FileAccess.get_file_as_string(path)
	var parsed = JSON.parse_string(text)
	return parsed if parsed is Dictionary else {}


func _color(values) -> Color:
	return Color(float(values[0]), float(values[1]), float(values[2]), 1.0)
