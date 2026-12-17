#!/usr/bin/env python3
"""Validate diagnostic sharing with real AOSP JSON and actual extracted UI/worker methods.

This is a separate release gate based on ESP12.12. It never changes the previous
UI refresh gate and never builds an APK. Evidence must stay outside the checkout.
"""
import argparse
import datetime
import hashlib
import importlib.util
import json
from pathlib import Path
import re
import subprocess
import sys
import xml.etree.ElementTree as ET

BASE_COMMIT = 'aa2ca1d2d67031e7707b694606b57f573381fda7'
DEFAULT_JDK = Path('/workspace/scratch/a686571aad44/android-toolchain/jdk')
DEFAULT_SDK = Path('/workspace/scratch/a686571aad44/android-toolchain/sdk')
JAVA_DIR = Path('android/app/src/main/java/com/reversewindows/android')
HELPERS = ('VmDiagnosticSummary', 'VmLiveProgress', 'VmLiveTicker', 'VmDiagnosticDispatch',
           'VmDiagnosticCheckpoint', 'VmSessionClock', 'VmBootOptions', 'VmStepRate')
TESTS = ('VmDiagnosticSummaryTest', 'VmDiagnosticShareFlowTest', 'VmLiveProgressTest',
         'VmLiveTickerTest', 'VmDiagnosticDispatchTest', 'VmDiagnosticCheckpointTest',
         'VmSessionSettingsTest', 'VmStepRateTest')
WORKER_METHODS = ('prepareDiagnosticShare', 'finishDiagnosticShare', 'logDiagnosticShareFailure')
MAIN_METHODS = ('diagnosticSessionId', 'diagnosticUiActive', 'beginDiagnosticRequest',
                'sameDiagnosticSession', 'finishDiagnosticRequest', 'diagnosticRequestFailed',
                'cancelDiagnosticUi', 'reportMatchesCurrentSession', 'prepareDiagnosticShare',
                'showDiagnosticDialog')


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def git(source, *args):
    return subprocess.check_output(['git', *args], cwd=source, text=True).strip()


def java_definition(text, name, record=False):
    if record:
        pattern = r'(?m)^[ \t]*(?:private\s+)?record\s+' + re.escape(name) + r'\s*\('
    else:
        pattern = (r'(?m)^[ \t]*(?:@\w+\s+)*(?:(?:private|public|protected|static|final|synchronized)\s+)*'
                   r'[\w.$<>?\[\]]+\s+' + re.escape(name) + r'\s*\(')
    matches = list(re.finditer(pattern, text))
    if len(matches) != 1:
        raise RuntimeError(f'Expected one declaration of {name}; found {len(matches)}')
    start = matches[0].start()
    opening = text.index('{', matches[0].end())
    state, depth, i = 'code', 0, opening
    while i < len(text):
        char, following = text[i], text[i:i + 2]
        if state in ('string', 'char'):
            if char == '\\':
                i += 2
                continue
            if char == ('"' if state == 'string' else "'"):
                state = 'code'
        elif state == 'line':
            if char == '\n':
                state = 'code'
        elif state == 'block':
            if following == '*/':
                state = 'code'
                i += 2
                continue
        elif following in ('//', '/*'):
            state = 'line' if following == '//' else 'block'
            i += 2
            continue
        elif char in ('"', "'"):
            state = 'string' if char == '"' else 'char'
        elif char == '{':
            depth += 1
        elif char == '}':
            depth -= 1
            if depth == 0:
                return text[start:i + 1]
        i += 1
    raise RuntimeError('Unclosed Java declaration: ' + name)


def generate_flow(source, output):
    main = (source / JAVA_DIR / 'MainActivity.java').read_text()
    worker = (source / JAVA_DIR / 'VmWorker.java').read_text()
    methods = {'worker': {name: java_definition(worker, name) for name in WORKER_METHODS},
               'main': {name: java_definition(main, name) for name in MAIN_METHODS}}
    methods['main']['DiagnosticUiRequest'] = java_definition(main, 'DiagnosticUiRequest', True)
    template = (source / 'tests/VmDiagnosticShareFlowTest.java.in').read_text()
    for section in ('worker', 'main'):
        marker = '// @' + section.upper() + '_METHODS@'
        if template.count(marker) != 1:
            raise RuntimeError('Expected one flow template marker: ' + marker)
        template = template.replace(marker, '\n\n'.join(methods[section].values()))
    generated = output / 'generated/VmDiagnosticShareFlowTest.java'
    generated.parent.mkdir(parents=True, exist_ok=True)
    generated.write_text(template)
    evidence = {section: {name: hashlib.sha256(code.encode()).hexdigest() for name, code in entries.items()}
                for section, entries in methods.items()}
    (output / 'extracted-methods.json').write_text(json.dumps(evidence, indent=2) + '\n')
    return generated


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source', type=Path, default=Path(__file__).resolve().parents[1])
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--jdk', type=Path, default=DEFAULT_JDK)
    parser.add_argument('--sdk', type=Path, default=DEFAULT_SDK)
    parser.add_argument('--json-source', type=Path)
    parser.add_argument('--benchmark', action='store_true')
    parser.add_argument('--android-typecheck', action='store_true')
    args = parser.parse_args()
    source, output = args.source.resolve(), args.output.resolve()
    if output == source or source in output.parents:
        raise SystemExit('Keep validation evidence outside the checkout')
    output.mkdir(parents=True, exist_ok=True)
    classes = output / 'classes'
    classes.mkdir(exist_ok=True)
    tracked = list((source / 'android/app/src/main/java').rglob('*.java'))
    tracked += [p for p in (source / 'android/app/src/main/res').rglob('*') if p.is_file()]
    tracked += [p for p in (source / 'tests').iterdir() if p.is_file() and (
        p.suffix in ('.java', '.py') or p.name in ('VmDiagnosticShareFlowTest.java.in', 'tsc_probe.cpp'))]
    tracked += [source / p for p in ('android/app/src/main/AndroidManifest.xml', 'android/app/build.gradle',
        'config/integration-manifest.json', 'config/dependencies.lock.json', 'scripts/construir-apk.sh')]
    tracked = sorted(set(tracked))
    before = {str(p.relative_to(source)): digest(p) for p in tracked}
    head = git(source, 'rev-parse', 'HEAD')
    report = {'schema': 'prime-diagnostic-share-java-validation-v1', 'source': str(source),
        'base_commit': BASE_COMMIT, 'source_head': head,
        'source_dirty': bool(git(source, 'status', '--porcelain')),
        'source_sha256': before, 'tests': [], 'commands': [],
        'started_utc': datetime.datetime.now(datetime.timezone.utc).isoformat(),
        'android_runtime_executed': False, 'android_binder_or_ui_executed': False,
        'windows_guest_executed': False, 'apk_built': False,
        'scope': 'Real AOSP JSON plus actual extracted request/menu methods with queue and Android-surface stand-ins; no JSON/parser double and no Android runtime measurement.'}

    def run(name, argv, timeout=60):
        argv = [str(value) for value in argv]
        started = datetime.datetime.now(datetime.timezone.utc)
        try:
            p = subprocess.run(argv, cwd=source, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                               text=True, timeout=timeout)
            text, code = p.stdout, p.returncode
        except subprocess.TimeoutExpired as e:
            text = e.stdout or ''
            if isinstance(text, bytes):
                text = text.decode(errors='replace')
            text += '\nFAIL: bounded test timeout\n'
            code = 124
        log = output / (name + '.log')
        log.write_text(text)
        report['commands'].append({'name': name, 'command': argv, 'exit_code': code, 'log': str(log),
            'log_sha256': digest(log), 'elapsed_seconds': (datetime.datetime.now(datetime.timezone.utc) - started).total_seconds()})
        print(name, 'PASS' if code == 0 else 'FAIL', flush=True)
        if code:
            raise RuntimeError(name + ' failed; see ' + str(log))
        return text

    try:
        report['java_version'] = run('java-version', [args.jdk / 'bin/java', '-version']).strip()
        spec = importlib.util.spec_from_file_location('prepare_android_json', source / 'tests/prepare_android_json.py')
        runtime = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(runtime)
        json_source = args.json_source.resolve() if args.json_source else output / 'aosp-json'
        report['json_runtime'] = runtime.prepare(json_source)
        generated = generate_flow(source, output)
        sources = [source / JAVA_DIR / (name + '.java') for name in HELPERS]
        sources += [source / 'tests' / (name + '.java') for name in TESTS if name != 'VmDiagnosticShareFlowTest']
        sources += [generated, *sorted(json_source.rglob('*.java'))]
        if args.benchmark:
            sources.append(source / 'tests/VmLiveTickerBench.java')
        run('javac-host', [args.jdk / 'bin/javac', '--release', '17', '-encoding', 'UTF-8', '-d', classes, *sources])
        for test in TESTS:
            argv = [args.jdk / 'bin/java', '-ea', '-cp', classes, 'com.reversewindows.android.' + test]
            if test == 'VmDiagnosticSummaryTest':
                argv.append(output / 'summary-fixtures')
            elif test == 'VmDiagnosticCheckpointTest':
                argv.append(output / 'checkpoint-reports')
            text = run(test, argv)
            markers = [line for line in text.splitlines() if '_PASS' in line]
            if not markers:
                raise RuntimeError('Missing success marker for ' + test)
            count = re.search(r'\bchecks=(\d+)\b', text)
            report['tests'].append({'name': test, 'status': 'PASS',
                'checks': int(count.group(1)) if count else None, 'markers': markers})
        if args.benchmark:
            text = run('VmLiveTickerBench', [args.jdk / 'bin/java', '-ea', '-cp', classes,
                'com.reversewindows.android.VmLiveTickerBench'])
            report['benchmark'] = json.loads(next(line for line in text.splitlines() if line.startswith('{')))

        if args.android_typecheck:
            generated = output / 'android-generated'
            generated.mkdir(exist_ok=True)
            android_classes = output / 'android-classes'
            android_classes.mkdir(exist_ok=True)
            manifest = ET.parse(source / 'android/app/src/main/AndroidManifest.xml')
            integration = json.loads((source / 'config/integration-manifest.json').read_text())
            lock = json.loads((source / 'config/dependencies.lock.json').read_text())
            gradle = (source / 'android/app/build.gradle').read_text()
            version = re.search(r"versionName\s*\(qramLab \? '([^']+)'", gradle).group(1)
            code = int(re.search(r'versionCode\s*\(qramLab \? (\d+)', gradle).group(1))
            application_id = integration['application_id'] + '.qramlab.esp124'
            mundo = next(c['commit'] for c in lock['components'] if c['key'] == 'mundo_x')
            manifest.getroot().set('package', application_id)
            manifest.getroot().find('application').set('{http://schemas.android.com/apk/res/android}label', 'Diagnostic sharing type check')
            manifest_path = generated / 'AndroidManifest.xml'
            manifest.write(manifest_path, encoding='utf-8', xml_declaration=True)
            android_jar = args.sdk / 'platforms/android-35/android.jar'
            run('android-resource-java', [args.sdk / 'build-tools/35.0.0/aapt', 'package', '-m',
                '--auto-add-overlay', '--custom-package', 'com.reversewindows.android', '--min-sdk-version', '26',
                '--target-sdk-version', '35', '-J', generated, '-M', manifest_path,
                '-S', source / 'android/app/src/main/res', '-I', android_jar])
            package = generated / 'com/reversewindows/android'
            package.mkdir(parents=True, exist_ok=True)
            (package / 'BuildConfig.java').write_text('package com.reversewindows.android;\npublic final class BuildConfig {\n'
                'public static final boolean DEBUG=false, QRAM_LAB=true;\n'
                f'public static final String APPLICATION_ID={json.dumps(application_id)};\n'
                f'public static final String VERSION_NAME={json.dumps(version)};\n'
                f'public static final int VERSION_CODE={code};\n'
                f'public static final String MUNDO_X_SHA={json.dumps(mundo)};\n}}\n')
            app_sources = sorted((source / 'android/app/src/main/java').rglob('*.java'))
            generated_sources = sorted(generated.rglob('*.java'))
            run('android-javac', [args.jdk / 'bin/javac', '--release', '17', '-encoding', 'UTF-8',
                '-cp', android_jar, '-d', android_classes, *app_sources, *generated_sources])
            report['android_typecheck'] = {'status': 'PASS', 'sdk': 35, 'java_release': 17,
                'application_sources': len(app_sources), 'generated_sources': len(generated_sources),
                'application_id': application_id, 'version_name': version, 'version_code': code,
                'mundo_x_commit': mundo, 'android_jar_sha256': digest(android_jar),
                'generated_sha256': {str(p.relative_to(output)): digest(p) for p in generated_sources},
                'android_runtime_executed': False, 'apk_built': False}

        changed = set(git(source, 'diff', '--name-only', BASE_COMMIT).splitlines())
        changed.update(git(source, 'ls-files', '--others', '--exclude-standard').splitlines())
        changed.discard('')
        allowed_product = {str(JAVA_DIR / (name + '.java')) for name in ('MainActivity', 'VmWorker', 'VmDiagnosticSummary')}
        allowed_metadata = {'android/app/build.gradle', 'scripts/construir-apk.sh', 'config/integration-manifest.json'}
        allowed_tests = {'tests/' + name for name in ('VmDiagnosticSummaryTest.java', 'VmDiagnosticShareFlowTest.java.in',
            'run_diagnostic_share.py', 'prepare_android_json.py', 'tsc_probe.cpp', 'run_tsc_probe.py')}
        unexpected = sorted(changed - allowed_product - allowed_metadata - allowed_tests)
        report['changed_paths_from_base'] = sorted(changed)
        report['scope_unexpected_paths'] = unexpected
        if unexpected:
            raise RuntimeError('Unexpected release scope: ' + ', '.join(unexpected))
        unchanged = ['tests/run_ui_refresh.py', str(JAVA_DIR / 'VmLiveTicker.java'), str(JAVA_DIR / 'VmLiveProgress.java')]
        report['prior_refresh_gate_and_clock_unchanged'] = all(
            (source / path).read_bytes() == subprocess.check_output(['git', 'show', BASE_COMMIT + ':' + path], cwd=source)
            for path in unchanged)
        if not report['prior_refresh_gate_and_clock_unchanged']:
            raise RuntimeError('Previous refresh gate or ticker changed')
        for file, names in {'MainActivity.java': ('onProgress',), 'VmWorker.java': ('runSlice',)}.items():
            path = str(JAVA_DIR / file)
            original = subprocess.check_output(['git', 'show', BASE_COMMIT + ':' + path], cwd=source, text=True)
            current = (source / path).read_text()
            for name in names:
                if java_definition(original, name) != java_definition(current, name):
                    raise RuntimeError('Protected execution/progress method changed: ' + file + ':' + name)
        report['native_jit_dependencies_unchanged'] = not git(source, 'diff', '--name-only', BASE_COMMIT, '--', 'src', 'deps', 'CMakeLists.txt')
        if not report['native_jit_dependencies_unchanged']:
            raise RuntimeError('Native/JIT scope changed')
        lock = json.loads((source / 'config/dependencies.lock.json').read_text())
        report['dependencies'] = {}
        for comp in lock['components']:
            actual = git(source / comp['checkout'], 'rev-parse', 'HEAD')
            clean = not bool(git(source / comp['checkout'], 'status', '--porcelain'))
            report['dependencies'][comp['key']] = {'expected': comp['commit'], 'actual': actual, 'clean': clean}
            if actual != comp['commit'] or not clean:
                raise RuntimeError('Dependency differs: ' + comp['key'])
        report['status'] = 'PASS'
    except Exception as error:
        report['status'], report['error'] = 'FAIL', str(error)
    finally:
        after = {str(p.relative_to(source)): digest(p) for p in tracked}
        report['source_unchanged_after_execution'] = before == after
        report['source_head_unchanged_after_execution'] = git(source, 'rev-parse', 'HEAD') == head
        if before != after:
            report['status'] = 'FAIL'
            report['changed_sources_during_execution'] = [p for p in before if before[p] != after[p]]
        report['finished_utc'] = datetime.datetime.now(datetime.timezone.utc).isoformat()
        (output / 'result.json').write_text(json.dumps(report, indent=2) + '\n')
        print(json.dumps({'status': report['status'], 'result': str(output / 'result.json'),
            'source_unchanged': report['source_unchanged_after_execution'], 'error': report.get('error')}, indent=2))
    return 0 if report['status'] == 'PASS' else 1


if __name__ == '__main__':
    sys.exit(main())
