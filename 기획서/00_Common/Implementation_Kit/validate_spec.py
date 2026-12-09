#!/usr/bin/env python3
"""Validate the delivered specification data; never build or run the engine.

Python 3.10+. Install the adjacent requirements.txt, then:
    python validate_spec.py
    python validate_spec.py --root PATH --report PATH

The default root is this script's parent, not the process working directory.
Schema retrieval is offline. Each run reads current files without modifying them.
"""
from __future__ import annotations

import argparse
import copy
import csv
import hashlib
import importlib.metadata
import io
import json
import math
import re
import sys
from collections import Counter
from datetime import datetime, timezone
from pathlib import Path

from jsonschema import Draft202012Validator, FormatChecker
from referencing import Registry, Resource
from referencing.exceptions import NoSuchResource


EXAMPLE_SCHEMAS = {
    "project.json": "project.schema.json", "scene.json": "scene.schema.json",
    "request.json": "command.schema.json", "reply.json": "reply.schema.json",
    "player-params.json": "player-params.schema.json",
    "enemy-params.json": "enemy-params.schema.json",
    "game-rules-params.json": "game-rules-params.schema.json",
    "player-state.json": "scriptstate.schema.json",
    "enemy-state.json": "scriptstate.schema.json",
    "game-rules-state.json": "scriptstate.schema.json",
    "manifest.json": "manifest.schema.json",
}
BASELINE = {"schemas": 12, "examples": 11, "backlog_tasks": 55,
            "scenarios": 40, "fixtures": 18, "api_functions": 29}


def require(condition, message):
    if not condition:
        raise AssertionError(message)


def nonempty_text(value):
    return isinstance(value, str) and bool(value.strip())


def unique_pairs(pairs):
    result = {}
    for key, value in pairs:
        if key in result:
            raise ValueError(f"Duplicate JSON object key: {key}")
        result[key] = value
    return result


def reject_constant(value):
    raise ValueError(f"Non-finite JSON number: {value}")


def offline_retrieve(uri):
    raise NoSuchResource(ref=uri)


def walk_values(value):
    yield value
    if isinstance(value, dict):
        for child in value.values():
            yield from walk_values(child)
    elif isinstance(value, list):
        for child in value:
            yield from walk_values(child)


def acyclic(graph):
    state, order = {}, []
    def visit(node):
        require(state.get(node) != 1, f"Dependency/inheritance cycle at {node}")
        if state.get(node) == 2:
            return
        state[node] = 1
        for dependency in graph[node]:
            require(dependency in graph, f"Missing referenced ID: {node} -> {dependency}")
            require(dependency != node, f"Self dependency: {node}")
            visit(dependency)
        state[node] = 2
        order.append(node)
    for node in graph:
        visit(node)
    return order


class Validator:
    def __init__(self, root):
        self.root = root
        self.files = {}
        self.checks = []
        self.documents = {}
        self.schemas = {}
        self.registry = Registry(retrieve=offline_retrieve)
        self.metrics = {}

    def safe_path(self, relative):
        path = (self.root / relative).resolve()
        require(path.is_relative_to(self.root), f"Path escapes specification root: {relative}")
        return path

    def read_bytes(self, relative):
        relative = str(relative).replace("\\", "/")
        if relative in self.files:
            return self.files[relative]["_bytes"]
        data = self.safe_path(relative).read_bytes()
        self.files[relative] = {
            "path": relative, "size_bytes": len(data),
            "sha256": hashlib.sha256(data).hexdigest(), "_bytes": data,
        }
        return data

    def read_json(self, relative):
        if relative not in self.documents:
            self.documents[relative] = json.loads(
                self.read_bytes(relative).decode("utf-8-sig"),
                object_pairs_hook=unique_pairs, parse_constant=reject_constant,
            )
        return self.documents[relative]

    def check(self, name, paths, function):
        record = {"id": name, "files": list(paths)}
        try:
            details = function()
            record.update(status="passed")
            if details is not None:
                record["details"] = details
        except Exception as exc:
            record.update(status="failed", error_type=type(exc).__name__, message=str(exc))
        self.checks.append(record)

    def validate_json(self, schema_name, value):
        validator = Draft202012Validator(self.schemas[schema_name],
                                        registry=self.registry, format_checker=FormatChecker())
        errors = sorted(validator.iter_errors(value), key=lambda e: str(list(e.absolute_path)))
        require(not errors, "; ".join(f"{list(e.absolute_path)}: {e.message}" for e in errors[:8]))

    def schemas_and_examples(self):
        schema_paths = sorted(self.root.glob("schemas/*.schema.json"))
        require(schema_paths, "No schema files found")
        self.metrics["schemas"] = len(schema_paths)
        for path in schema_paths:
            relative = path.relative_to(self.root).as_posix()
            def inspect(path=path, relative=relative):
                data = self.read_json(relative)
                Draft202012Validator.check_schema(data)
                require(data.get("$schema") == "https://json-schema.org/draft/2020-12/schema",
                        f"Unexpected dialect in {relative}")
                require(nonempty_text(data.get("$id")), f"Missing schema $id in {relative}")
                self.schemas[path.name] = data
                return {"schema_id": data["$id"]}
            self.check("schema." + path.name, [relative], inspect)

        def build_registry():
            ids = [data["$id"] for data in self.schemas.values()]
            require(len(ids) == len(set(ids)), "Duplicate schema $id")
            self.registry = self.registry.with_resources(
                (data["$id"], Resource.from_contents(data)) for data in self.schemas.values())
            reference_count = 0
            for data in self.schemas.values():
                resolver = self.registry.resolver(data["$id"])
                for node in walk_values(data):
                    if isinstance(node, dict) and "$ref" in node:
                        resolver.lookup(node["$ref"])
                        reference_count += 1
            return {"offline": True, "resolved_schema_references": reference_count}
        self.check("schema.registry_and_references",
                   [p.relative_to(self.root).as_posix() for p in schema_paths], build_registry)

        example_paths = sorted(self.root.glob("examples/*.json"))
        self.metrics["examples"] = len(example_paths)
        for path in example_paths:
            relative = path.relative_to(self.root).as_posix()
            schema_name = EXAMPLE_SCHEMAS.get(path.name)
            def inspect(relative=relative, schema_name=schema_name, path=path):
                require(schema_name is not None, f"No declared schema mapping for {path.name}")
                self.validate_json(schema_name, self.read_json(relative))
                return {"schema": "schemas/" + schema_name}
            self.check("example." + path.name,
                       [relative] + (["schemas/" + schema_name] if schema_name else []), inspect)
        self.check("example.inventory", ["examples/"], lambda: require(
            {p.name for p in example_paths} == set(EXAMPLE_SCHEMAS),
            "Missing or undeclared examples; update explicit schema mappings when the contract changes"))

    def negative_cases(self):
        cases = []
        scene = copy.deepcopy(self.read_json("examples/scene.json"))
        first = next(iter(scene["entities"].values()))
        first["components"]["Transform"]["scale"][0] = 0
        cases.append(("zero_scale", "scene.schema.json", scene, "examples/scene.json"))
        command = copy.deepcopy(self.read_json("examples/request.json"))
        command.pop("expected_revision", None)
        cases.append(("missing_expected_revision", "command.schema.json", command, "examples/request.json"))
        reply = copy.deepcopy(self.read_json("examples/reply.json"))
        reply["status"] = "accepted"
        reply.pop("job_id", None)
        cases.append(("accepted_missing_job", "reply.schema.json", reply, "examples/reply.json"))
        for name, schema_name, value, source in cases:
            def rejected(schema_name=schema_name, value=value):
                errors = list(Draft202012Validator(self.schemas[schema_name],
                    registry=self.registry, format_checker=FormatChecker()).iter_errors(value))
                require(bool(errors), "Invalid fixture was incorrectly accepted")
                return {"invalid_value_rejected": True, "first_error": errors[0].message[:1000]}
            self.check("negative." + name, [source, "schemas/" + schema_name], rejected)
        self.metrics["negative_cases"] = len(cases)

    def backlog(self):
        data = self.read_json("BACKLOG.json")
        tasks = data["tasks"]
        self.metrics["backlog_tasks"] = len(tasks)
        require(data.get("implementation_status") == "not_implemented_by_this_deliverable",
                "Backlog must not claim implemented status")
        require(data.get("task_count") == len(tasks), "Declared backlog task_count differs")
        ids = [task["id"] for task in tasks]
        require(len(ids) == len(set(ids)), "Duplicate backlog task ID")
        by_id = {task["id"]: task for task in tasks}
        fields = {"id", "stage", "title", "depends_on", "area", "inputs", "implementation",
                  "deliverables", "acceptance", "status", "completion_evidence"}
        for task in tasks:
            require(fields <= task.keys(), f"Missing backlog fields in {task.get('id')}")
            match = re.fullmatch(r"S([0-7])-\d{2}", task["id"])
            require(match is not None and type(task["stage"]) is int
                    and int(match[1]) == task["stage"], f"ID/stage mismatch: {task['id']}")
            for field in ("title", "area", "inputs", "implementation", "acceptance"):
                require(nonempty_text(task[field]), f"Empty {field}: {task['id']}")
            require(task["status"] == "planned", f"Non-planned backlog task: {task['id']}")
            require(task["completion_evidence"] == [], f"Unexecuted task has completion evidence: {task['id']}")
            for field in ("depends_on", "deliverables"):
                require(isinstance(task[field], list) and all(nonempty_text(x) for x in task[field]),
                        f"Invalid {field}: {task['id']}")
                require(len(task[field]) == len(set(task[field])), f"Duplicate {field}: {task['id']}")
            require(bool(task["deliverables"]), f"No deliverables: {task['id']}")
            for dependency in task["depends_on"]:
                require(dependency in by_id, f"Missing task dependency: {dependency}")
                require(by_id[dependency]["stage"] <= task["stage"],
                        f"Task depends on a later stage: {task['id']} -> {dependency}")
        order = acyclic({t["id"]: t["depends_on"] for t in tasks})
        require({t["stage"] for t in tasks} == set(range(8)), "Backlog must cover stages 0-7")
        return {"tasks": len(tasks), "dag_valid": True, "topological_order": order,
                "stage_counts": dict(sorted(Counter(t["stage"] for t in tasks).items()))}

    def backlog_csv(self):
        records = list(csv.DictReader(io.StringIO(self.read_bytes("BACKLOG.csv").decode("utf-8-sig"))))
        tasks = self.read_json("BACKLOG.json")["tasks"]
        by_id = {t["id"]: t for t in tasks}
        require(len(records) == len(tasks), "CSV/JSON task count differs")
        require(len({r["id"] for r in records}) == len(records), "Duplicate CSV ID")
        require({r["id"] for r in records} == set(by_id), "CSV/JSON task IDs differ")
        for record in records:
            task = by_id[record["id"]]
            for field, value in record.items():
                require(field in task, f"Unexpected CSV field {field}")
                expected = "; ".join(task[field]) if isinstance(task[field], list) else str(task[field])
                require(value == expected, f"CSV/JSON mismatch: {task['id']}.{field}")
        return {"matching_csv_rows": len(records)}

    def scenarios(self):
        spec = self.read_json("tests/scenarios.json")
        require(spec.get("fixtures_file") == "fixtures.json", "Unexpected fixture reference")
        fixtures_doc = self.read_json("tests/fixtures.json")
        fixtures = fixtures_doc["fixtures"]
        cases = spec["cases"]
        self.metrics.update(scenarios=len(cases), fixtures=len(fixtures))
        require(spec.get("case_count") == len(cases), "Declared case_count differs")
        require(spec.get("status") == fixtures_doc.get("status") == "planned",
                "Scenarios and fixture inventory must remain planned")
        require(isinstance(fixtures, dict) and fixtures, "Missing fixture definitions")
        for key, fixture in fixtures.items():
            require(nonempty_text(key) and nonempty_text(fixture.get("kind"))
                    and nonempty_text(fixture.get("description")), f"Incomplete fixture: {key}")
        fixture_graph = {}
        for key, fixture in fixtures.items():
            parent = fixture.get("inherits")
            require(parent is None or nonempty_text(parent), f"Invalid fixture inheritance: {key}")
            fixture_graph[key] = [] if parent is None else [parent]
        acyclic(fixture_graph)
        ids = [case["id"] for case in cases]
        require(len(ids) == len(set(ids)), "Duplicate scenario ID")
        fields = {"id", "status", "stage", "title", "kind", "fixture", "setup", "actions",
                  "expected", "evidence", "portability_limits"}
        used = set()
        for case in cases:
            require(fields <= case.keys(), f"Incomplete case: {case.get('id')}")
            require(re.fullmatch(r"T-[A-Z]+-\d{2}", case["id"]), f"Invalid case ID: {case['id']}")
            require(type(case["stage"]) is int and 0 <= case["stage"] <= 7, f"Invalid stage: {case['id']}")
            require(case["status"] == "planned", f"Unexecuted case claims completion: {case['id']}")
            references = case["fixture"] if isinstance(case["fixture"], list) else [case["fixture"]]
            require(references and all(nonempty_text(ref) for ref in references),
                    f"Invalid fixture reference: {case['id']}")
            require(len(references) == len(set(references)), f"Duplicate fixture reference: {case['id']}")
            for reference in references:
                require(reference in fixtures, f"Unknown fixture: {case['id']} -> {reference}")
                used.add(reference)
            for field in ("title", "kind"):
                require(nonempty_text(case[field]), f"Empty {field}: {case['id']}")
            for field in ("setup", "actions", "expected", "evidence", "portability_limits"):
                require(isinstance(case[field], list) and case[field]
                        and all(nonempty_text(item) for item in case[field]),
                        f"Invalid list {field}: {case['id']}")
        return {"scenario_ids": ids, "fixture_ids": sorted(fixtures),
                "referenced_fixtures": sorted(used), "unreferenced_fixtures": sorted(set(fixtures)-used),
                "all_planned": True, "fixture_inheritance_acyclic": True}

    def api(self):
        data = self.read_json("api/game_api.json")
        functions = data["functions"]
        names = [f["name"] for f in functions]
        self.metrics["api_functions"] = len(functions)
        require(len(names) == len(set(names)), "Duplicate API function name")
        require(len(functions) == BASELINE["api_functions"], "API inventory changed; review versioned contract baseline")
        require(data.get("status") == "implementation_contract_not_implemented", "API must remain implementation contract")
        hooks = set(data["lifecycle"]["hooks"]) | {"timer_callback"}
        require({"on_post_physics", "on_end_tick"} <= hooks, "Missing post/end lifecycle hooks")
        by_name = {f["name"]: f for f in functions}
        for function in functions:
            for field in ("name", "returns", "effects", "phase", "contract"):
                require(nonempty_text(function.get(field)), f"Incomplete API {field}: {function.get('name')}")
            require(function["phase"] in data["phase_definitions"], f"Unknown phase: {function['name']}")
            permitted = function.get("permitted_hooks")
            require(isinstance(permitted, list) and permitted and set(permitted) <= hooks,
                    f"Invalid permitted hooks: {function['name']}")
            require(len(permitted) == len(set(permitted)), f"Duplicate permitted hook: {function['name']}")
            arguments = function["arguments"]
            require(len({x['name'] for x in arguments}) == len(arguments), f"Duplicate argument: {function['name']}")
            require(all(nonempty_text(x.get('name')) and nonempty_text(x.get('type')) for x in arguments),
                    f"Incomplete API argument: {function['name']}")
            if function["name"].startswith("ctx.state."):
                require([a['name'] for a in arguments[:3]] == ['entity','moduleKey','field'],
                        f"State address must name entity/module/field: {function['name']}")
            if function["name"].startswith(("ctx.physics.", "ctx.navigation.", "ctx.character.", "ctx.camera.")):
                require(set(permitted) == {"on_fixed_update", "on_post_physics"},
                        f"Query/motor/camera pre/post contract differs: {function['name']}")
        require([a['type'] for a in by_name['ctx.camera.moveDirection']['arguments']] == ['Vec2'],
                "Camera move helper input differs")
        require(by_name['ctx.camera.moveDirection']['returns'] == 'Vec3', "Camera move helper return differs")
        require([a['type'] for a in by_name['ctx.camera.aimDirection']['arguments']] == ['Entity'],
                "Camera aim helper input differs")
        require(by_name['ctx.camera.aimDirection']['returns'] == 'Vec3', "Camera aim helper return differs")
        require('ctx.navigation.findPath' in by_name, "Missing navigation helper")
        require(not any('applydamage' in x.lower() for x in names), "Native damage helper contradicts Luau combat ownership")
        project = self.read_json('examples/project.json')
        for module_key, module in project['script_modules'].items():
            for permission in module['state_permissions']:
                require(permission['module_key'] in project['script_modules'], f"Unknown permission target module: {module_key}")
                require(set(permission['hooks']) <= hooks, f"Unknown permission hook: {module_key}")
        for target in ('player','enemy'):
            rules = project['script_modules']['game_rules']['state_permissions']
            require(any(r['access']=='write' and r['target']=='module' and r['module_key']==target
                        and {'health','phase','phase_tick'} <= set(r['fields'])
                        and set(r['hooks'])=={'on_end_tick'} for r in rules),
                    f"GameRules cannot atomically resolve target state: {target}")
        return {"function_names": names, "hooks": sorted(hooks), "state_cross_target_permissions": True}

    def example_references(self):
        project = self.read_json('examples/project.json')
        scene = self.read_json('examples/scene.json')
        entities = scene['entities']
        require(project['project_id'] == scene['project_id'], 'Project/scene UUID mismatch')
        require(project['project_revision'] == scene['project_revision'], 'Project/scene revision mismatch')
        require(project['default_scene_id'] == scene['scene_id'], 'Default scene ID mismatch')
        require(project['scenes'][scene['scene_id']] == 'examples/scene.json', 'Scene path mapping differs')
        graph = {}
        checked = []
        for entity_id, entity in entities.items():
            parent = entity['parent_id']; graph[entity_id] = [] if parent is None else [parent]
            components = entity['components']; transform = components['Transform']
            require(math.isclose(sum(x*x for x in transform['rotation_xyzw']),1.0,rel_tol=0,abs_tol=1e-4),
                    f'Non-unit quaternion: {entity_id}')
            if 'Collider' in components:
                c = components['Collider']
                require(transform['scale'] == [1,1,1], f'Prototype physical scale must be unit: {entity_id}')
                if c['shape']=='capsule':require(c['total_height']>=2*c['radius'], f'Invalid capsule: {entity_id}')
            if 'CharacterMotor' in components:
                require(components.get('Collider',{}).get('shape')=='capsule', f'Motor needs capsule: {entity_id}')
                c=components['Collider'];require(c['local_offset']==[0,0,c['total_height']/2],f'Foot origin offset mismatch: {entity_id}')
            if 'Camera' in components:
                c=components['Camera'];require(c['target_entity_id'] in entities,f'Camera target missing: {entity_id}')
                require(c['near_plane']<c['far_plane'],f'Camera clip range invalid: {entity_id}')
            if 'MeshRenderer' in components:
                for field in ('mesh_asset_id','material_asset_id'):
                    require(components['MeshRenderer'][field] in project['assets'],f'Asset reference missing: {entity_id}.{field}')
            behaviour=components.get('ScriptBehaviour')
            if behaviour:
                key=behaviour['module_key'];require(key in project['script_modules'],f'Module missing: {key}')
                module=project['script_modules'][key]
                require(behaviour['module_asset_id']==module['asset_id'],f'Module asset differs: {key}')
                require(module['asset_id'] in project['assets'],f'Module asset not registered: {key}')
                for field in ('params_schema','state_schema'):
                    require(behaviour[field]==module[field],f'Module {field} differs: {key}')
                    require(Path(module[field]).name in self.schemas,f'Unknown module schema: {key}')
                self.validate_json(Path(module['params_schema']).name,behaviour['params'])
                expected=self.read_json(f'examples/{key.replace("_","-")}-params.json')
                require(behaviour['params']==expected,f'Scene/parameter fixture mismatch: {key}')
                state=self.read_json(f'examples/{key.replace("_","-")}-state.json')
                require(state['entity_id']==entity_id and state['module_key']==key,f'State entity/module mismatch: {key}')
                require(state['project_id']==project['project_id'] and state['scene_id']==scene['scene_id'],f'State project/scene mismatch: {key}')
                if 'health' in state['state']:
                    require(state['state']['health']<=expected['max_health'],f'Health exceeds config: {key}')
                checked.append(key)
        acyclic(graph)
        require(set(checked)==set(project['script_modules']), 'Declared module missing from specification scene')
        request=self.read_json('examples/request.json'); reply=self.read_json('examples/reply.json')
        for key in ('request_id','command','project_id'):
            require(request[key]==reply[key],f'Example request/reply {key} mismatch')
        require(reply['revision_before']==request['expected_revision'] and reply['revision_after']==reply['revision_before']+1,
                'Example commit revisions mismatch')
        actions=project['input_actions']
        require(set(actions)=={'move','attack','dash','restart','look','pause'},'Canonical input actions differ')
        require(actions['move']['kind']=='axis2' and actions['move']['units']=='normalized_2d','Move units differ')
        require(actions['look']['kind']=='delta2' and actions['look']['units']=='radians_per_tick','Look units differ')
        return {'scene_entities':len(entities),'referenced_modules':sorted(checked),'asset_source_existence_checked':False}

    def duplicate_values(self):
        common=self.read_json('tests/fixtures.json')['common_contract']
        project=self.read_json('examples/project.json')
        require(common['fixed_tick_hz']==project['world']['fixed_tick_hz'],'Fixed tick Hz mismatch')
        player=self.read_json('examples/player-params.json');enemy=self.read_json('examples/enemy-params.json')
        mapping={
          'player':{'max_health':'hp','move_speed':'walk_speed_mps','dash_speed':'dash_speed_mps',
                    'dash_duration_ticks':'dash_duration_ticks','dash_cooldown_ticks':'dash_cooldown_ticks',
                    'attack_startup_ticks':'attack_windup_ticks','attack_active_ticks':'attack_active_ticks',
                    'attack_recovery_ticks':'attack_recovery_ticks','attack_damage':'attack_damage'},
          'enemy':{'max_health':'hp','move_speed':'move_speed_mps','attack_damage':'attack_damage',
                   'attack_startup_ticks':'attack_windup_ticks','attack_active_ticks':'attack_active_ticks',
                   'attack_recovery_ticks':'attack_recovery_ticks'}}
        comparisons=[]
        for key,params in (('player',player),('enemy',enemy)):
            for param,fixture_field in mapping[key].items():
                require(params[param]==common[key][fixture_field],f'Duplicate {key} value differs: {param}/{fixture_field}')
                comparisons.append({'module':key,'parameter':param,'fixture_field':fixture_field,'value':params[param]})
        inv=common['player']['dash_invulnerability_relative_ticks']
        require(inv[0]==0 and inv[1]-inv[0]==player['dash_invulnerable_ticks'],'Invulnerability interval mismatch')
        require(player['dash_invulnerable_ticks']<=player['dash_duration_ticks'],'Invulnerability exceeds dash duration')
        nominal=player['dash_speed']*player['dash_duration_ticks']/common['fixed_tick_hz']
        require(math.isclose(nominal,common['player']['dash_nominal_distance_m'],abs_tol=1e-9),'Dash distance mismatch')
        require(enemy['aggro_range']<enemy['disengage_range'],'Enemy disengage hysteresis invalid')
        optional=[]
        for key in ('attack_range','aggro_range','disengage_range'):
            match=next((name for name in (key,key+'_m') if name in common['enemy']),None)
            if match:
                require(enemy[key]==common['enemy'][match],f'Enemy fixture range differs: {key}')
            else:optional.append(key)
        axes=common['coordinate_system'];world=project['world']
        require((axes['handedness'],axes['forward'],axes['right'],axes['up'])==('left','+X','+Y','+Z'),'Fixture coordinate axes differ')
        require(world['axes']=='X-forward_Y-right_Z-up_LH' and axes['distance_unit']==world['distance_unit'],'Project/test world convention differs')
        return {'numeric_comparisons':comparisons,'derived_dash_distance_m':nominal,
                'enemy_ranges_not_duplicated_in_test_common_contract':optional}

    def manifest(self):
        manifest=self.read_json('examples/manifest.json')
        require(manifest['profile']=='contract_fixture' and manifest['validation_status']=='not_built',
                'Contract fixture manifest must not claim a native build')
        paths=[f['path'] for f in manifest['files']]
        require(len(paths)==len(set(paths)), 'Duplicate manifest path')
        checked=[]
        for entry in manifest['files']:
            raw=self.read_bytes(entry['path'])
            require(len(raw)==entry['size_bytes'],f'Manifest size differs: {entry["path"]}')
            require(hashlib.sha256(raw).hexdigest()==entry['sha256'],f'Manifest hash differs: {entry["path"]}')
            checked.append(entry['path'])
        require(set(checked)=={'examples/'+name for name in EXAMPLE_SCHEMAS if name!='manifest.json'},
                'Fixture manifest must cover the other delivered JSON examples exactly')
        return {'verified_files':checked,'native_package_checked':False}

    def inputs_unchanged(self):
        for relative,item in self.files.items():
            require(hashlib.sha256(self.safe_path(relative).read_bytes()).hexdigest()==item['sha256'],
                    f'Input changed during this run; rerun validation: {relative}')
        return {'stable_input_files':len(self.files)}

    def report(self):
        failures=[check for check in self.checks if check['status']=='failed']
        inputs=[]
        for relative,item in sorted(self.files.items()):
            associated=[check for check in self.checks if relative in check['files']]
            inputs.append({k:v for k,v in item.items() if not k.startswith('_')} | {
                'status':'failed' if any(c['status']=='failed' for c in associated) else 'passed',
                'checks':[c['id'] for c in associated]})
        return {
            'report_schema_version':'1.0',
            'generated_at_utc':datetime.now(timezone.utc).isoformat(),
            'status':'failed' if failures else 'passed',
            'validation_scope':'specification_data_only',
            'spec_validation_only':True,
            'native_gpu_api_run_not_performed':True,
            'not_performed':['C++ compilation','engine or gameplay execution','GPU rendering',
                             'frontier model API requests','Steam operations','GLB/model/source-file existence',
                             'Markdown/PDF content or layout review'],
            'root':str(self.root),
            'runtime':{'python':sys.version.split()[0],
                       'jsonschema':importlib.metadata.version('jsonschema'),
                       'referencing':importlib.metadata.version('referencing')},
            'package_baseline_counts':BASELINE,
            'observed_counts':self.metrics,
            'baseline_counts_match':all(self.metrics.get(k)==v for k,v in BASELINE.items()),
            'summary':{'checks':len(self.checks),'passed':len(self.checks)-len(failures),'failed':len(failures)},
            'checked_files':inputs,
            'checks':self.checks,
        }


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--root',type=Path,default=Path(__file__).resolve().parent)
    parser.add_argument('--report',type=Path,help='Default: ROOT/SPEC_VALIDATION_REPORT.json')
    args=parser.parse_args()
    root=args.root.expanduser().resolve()
    report_path=args.report.expanduser().resolve() if args.report else root/'SPEC_VALIDATION_REPORT.json'
    v=Validator(root)
    v.check('load.schemas_and_examples',[],v.schemas_and_examples)
    v.check('load.negative_cases',[],v.negative_cases)
    v.check('backlog.structure_and_dag',['BACKLOG.json'],v.backlog)
    v.check('backlog.csv_parity',['BACKLOG.json','BACKLOG.csv'],v.backlog_csv)
    v.check('tests.scenario_fixture_references',['tests/scenarios.json','tests/fixtures.json'],v.scenarios)
    v.check('api.signatures_phases_permissions',['api/game_api.json','examples/project.json'],v.api)
    example_files=['examples/'+name for name in EXAMPLE_SCHEMAS if name!='manifest.json']
    v.check('examples.cross_references_and_semantics',example_files,v.example_references)
    v.check('fixtures.duplicate_numeric_contracts',['examples/project.json','examples/player-params.json',
            'examples/enemy-params.json','examples/scene.json','tests/fixtures.json'],v.duplicate_values)
    v.check('manifest.fixture_hashes',['examples/manifest.json']+example_files,v.manifest)
    def empty_scene():
        require('empty_project' in v.read_json('tests/fixtures.json')['fixtures'],'Missing empty project fixture')
        scene=copy.deepcopy(v.read_json('examples/scene.json'));scene['entities']={}
        v.validate_json('scene.schema.json',scene)
        return {'empty_scene_supported_for_stage_0':True}
    v.check('fixtures.empty_scene_schema_compatibility',
            ['tests/fixtures.json','schemas/scene.schema.json','examples/scene.json'],empty_scene)
    v.check('inputs.stable_during_validation',list(v.files),v.inputs_unchanged)
    report=v.report()
    report_path.parent.mkdir(parents=True,exist_ok=True)
    report_path.write_text(json.dumps(report,ensure_ascii=False,indent=2,allow_nan=False)+'\n',encoding='utf-8')
    print(json.dumps({'status':report['status'],'scope':report['validation_scope'],
                      'counts':report['observed_counts'],'summary':report['summary'],
                      'report':str(report_path),'native_gpu_api_run_not_performed':True},ensure_ascii=False))
    if report['status']=='failed':
        for failure in report['checks']:
            if failure['status']=='failed':
                print(f"FAILED {failure['id']}: {failure['message']}",file=sys.stderr)
        return 1
    return 0


if __name__=='__main__':
    raise SystemExit(main())
