// Unit test for check_behavior_script (src/script_check.cpp). No engine needed.
#include "script_check.h"

#include <cstdio>
#include <string>

using wordspace::check_behavior_script;

static int failures = 0;
static const std::string SANDBOX = "user://worlds/default/";

static void expect(bool ok_expected, const std::string &src, const char *name, const char *must_mention = nullptr) {
	auto r = check_behavior_script(src, SANDBOX);
	bool mentioned = true;
	if (must_mention) {
		mentioned = false;
		for (auto &i : r.issues) {
			mentioned = mentioned || i.message.find(must_mention) != std::string::npos;
		}
	}
	if (r.ok() != ok_expected || !mentioned) {
		failures++;
		std::printf("FAIL %s (expected %s)\n", name, ok_expected ? "ok" : "rejected");
		for (auto &i : r.issues) {
			std::printf("    line %d %s: %s\n", i.line, i.is_error ? "error" : "warning", i.message.c_str());
		}
	} else {
		std::printf("ok   %s\n", name);
	}
}

int main() {
	const std::string head = "extends Behavior\n";
	expect(true, head + "func _tick(delta):\n\ttarget.rotate_y(delta)\n", "simple spin");
	expect(true, head + "# OS.execute in a comment is fine\nvar s = \"OS FileAccess get_tree\"\n", "names in comments and strings");
	expect(true, head + "func _ready():\n\tvar p = load(\"sounds/pop.wav\")\n\tvar q = preload(\"res://assets/x.png\")\n\tvar r = load(\"user://worlds/default/behaviors/x.gd\")\n", "allowed loads");
	expect(true, head + "func _ready():\n\tawait after(1.0)\n\tvar t = create_tween()\n", "tweens and timers");
	expect(true, head + "func _tick(delta):\n\twhile true:\n\t\tbreak\n", "while true is only a warning", "while true");
	expect(true, head + "func f():\n\tvar d = {\"os\": 1}\n\td.OS = 2\n", "member named like a class");

	expect(false, "func _tick(d):\n\tpass\n", "missing extends", "extends Behavior");
	expect(false, "extends Node3D\n", "wrong base", "extends Behavior");
	expect(false, "extends Behavior.Foo\n", "dotted base");
	expect(false, head + "class_name Spinner\n", "class_name", "class_name");
	expect(false, "@tool\n" + head, "@tool", "@tool");
	expect(false, head + "func _process(delta):\n\tpass\n", "_process", "_tick");
	expect(false, head + "func _physics_process(delta):\n\tpass\n", "_physics_process");
	expect(false, head + "func _ready():\n\tOS.execute(\"rm\", [])\n", "OS", "OS");
	expect(false, head + "func _ready():\n\tvar f = FileAccess.open(\"x\", 1)\n", "FileAccess");
	expect(false, head + "func _ready():\n\tvar h = HTTPRequest.new()\n", "HTTPRequest");
	expect(false, head + "func _ready():\n\tget_tree().quit()\n", "get_tree", "after(");
	expect(false, head + "func _ready():\n\ttarget.get_tree().quit()\n", "get_tree via another node");
	expect(false, head + "func _ready():\n\tget_node(\"/root/Wordspace\").queue_free()\n", "/root path", "/root");
	expect(false, head + "func _ready():\n\t$\"/root/Wordspace\".queue_free()\n", "$/root");
	expect(false, head + "func _ready():\n\tvar p = \"x\"\n\tload(p)\n", "non-literal load", "literal");
	expect(false, head + "func _ready():\n\tload(\"/etc/passwd\")\n", "absolute load");
	expect(false, head + "func _ready():\n\tload(\"user://other/x.gd\")\n", "load outside sandbox");
	expect(false, head + "func _ready():\n\tload(\"behaviors/../../x.gd\")\n", "load with ..");
	expect(false, head + "func _ready():\n\tload(\"res://main.tscn\")\n", "load app scene");
	expect(false, head + "func _ready():\n\tvar e = Engine.get_singleton(\"x\")\n", "Engine");
	expect(false, head + "func _ready():\n\tvar o = str_to_var(\"Object(Node,...)\")\n", "str_to_var");
	expect(false, head + "func _ready():\n\tset_script(null)\n", "set_script");
	expect(false, head + "class Inner extends Node:\n\tpass\n", "inner class with another base");
	expect(false, head + "var s = \"\"\"\nmulti\nline\"\"\"\nfunc _ready():\n\tOS.alert(\"x\")\n", "line counting after a triple-quoted string");

	auto r = check_behavior_script(head + "var s = \"\"\"\nmulti\nline\"\"\"\nfunc _ready():\n\tOS.alert(\"x\")\n", SANDBOX);
	if (r.issues.empty() || r.issues[0].line != 6) {
		failures++;
		std::printf("FAIL line number after triple-quoted string: %d\n", r.issues.empty() ? -1 : r.issues[0].line);
	}

	std::printf(failures ? "%d FAILED\n" : "all passed\n", failures);
	return failures ? 1 : 0;
}
