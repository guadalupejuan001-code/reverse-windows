#!/usr/bin/env python3
"""Compile and execute the UI refresh Java contracts without Android or an APK build."""
import argparse
import datetime
import hashlib
import json
from pathlib import Path
import re
import subprocess
import sys
import xml.etree.ElementTree as ET


BASE_COMMIT = '8b51626fbb98636af75ccce4366d5ce69a324b06'
DEFAULT_JDK = Path('/workspace/scratch/a686571aad44/android-toolchain/jdk')
DEFAULT_SDK = Path('/workspace/scratch/a686571aad44/android-toolchain/sdk')
JAVA_DIR = Path('android/app/src/main/java/com/reversewindows/android')
HELPERS = ('VmLiveProgress', 'VmLiveTicker', 'VmDiagnosticDispatch', 'VmDiagnosticCheckpoint',
           'VmSessionClock', 'VmBootOptions', 'VmStepRate')
TESTS = ('VmLiveProgressTest', 'VmLiveTickerTest', 'VmDiagnosticDispatchTest',
         'VmDiagnosticCheckpointTest', 'VmSessionSettingsTest', 'VmStepRateTest')


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def git(source, *args):
    return subprocess.check_output(['git', *args], cwd=source, text=True).strip()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--source', type=Path, default=Path(__file__).resolve().parents[1])
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--jdk', type=Path, default=DEFAULT_JDK)
    parser.add_argument('--sdk', type=Path, default=DEFAULT_SDK)
    parser.add_argument('--benchmark', action='store_true')
    parser.add_argument('--android-typecheck', action='store_true',
                        help='Compile all app Java against SDK35; generate only R/BuildConfig, never an APK')
    args = parser.parse_args()
    source, output = args.source.resolve(), args.output.resolve()
    if output == source or source in output.parents:
        raise SystemExit('Keep test evidence outside the checkout')
    output.mkdir(parents=True, exist_ok=True)
    classes = output / 'classes'
    classes.mkdir(exist_ok=True)
    sources = [source / JAVA_DIR / (name + '.java') for name in HELPERS]
    sources += [source / 'tests' / (name + '.java') for name in TESTS]
    if args.benchmark:
        sources.append(source / 'tests/VmLiveTickerBench.java')
    tracked = sources + [source / JAVA_DIR / 'VmWorker.java', source / JAVA_DIR / 'MainActivity.java',
                         source / 'tests/run_ui_refresh.py']
    if args.android_typecheck:
        tracked += list((source / 'android/app/src/main/java').rglob('*.java'))
        tracked += [path for path in (source / 'android/app/src/main/res').rglob('*') if path.is_file()]
        tracked += [source / 'android/app/src/main/AndroidManifest.xml', source / 'android/app/build.gradle',
                    source / 'config/integration-manifest.json', source / 'config/dependencies.lock.json']
    tracked = sorted(set(tracked))
    before = {str(path.relative_to(source)): digest(path) for path in tracked}
    start_head = git(source, 'rev-parse', 'HEAD')
    source_status = git(source, 'status', '--porcelain')
    report = {'schema': 'prime-ui-refresh-java-validation-v1',
              'started_utc': datetime.datetime.now(datetime.timezone.utc).isoformat(),
              'source': str(source), 'base_commit': BASE_COMMIT, 'source_head': start_head,
              'source_dirty': bool(source_status), 'source_status_at_compile': source_status.splitlines(),
              'execution': 'Host JVM, Java 17 source target', 'android_runtime_executed': False,
              'windows_guest_executed': False, 'apk_built': False,
              'warning': 'The scheduler tests exercise pure Java contracts. Host microbenchmarks do not measure Android drawing, Choreographer, UI responsiveness, native capture, or guest performance.',
              'source_sha256': before, 'tests': [], 'commands': []}

    def run(name, command, timeout=45):
        command = [str(part) for part in command]
        started = datetime.datetime.now(datetime.timezone.utc)
        try:
            result = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                    text=True, cwd=source, timeout=timeout)
            stdout, code = result.stdout, result.returncode
        except subprocess.TimeoutExpired as error:
            stdout = error.stdout or ''
            if isinstance(stdout, bytes):
                stdout = stdout.decode(errors='replace')
            stdout += '\nFAIL: process exceeded bounded test timeout\n'
            code = 124
        log = output / (name + '.log')
        log.write_text(stdout)
        report['commands'].append({'name': name, 'command': command, 'exit_code': code,
                                   'log': str(log), 'log_sha256': digest(log),
                                   'elapsed_seconds': (datetime.datetime.now(datetime.timezone.utc) - started).total_seconds()})
        print(name, 'PASS' if code == 0 else 'FAIL', flush=True)
        if code:
            raise RuntimeError(name + ' failed; see ' + str(log))
        return stdout

    try:
        report['java_version'] = run('java-version', [args.jdk / 'bin/java', '-version']).strip()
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
            mundo = next(component['commit'] for component in lock['components'] if component['key'] == 'mundo_x')
            manifest.getroot().set('package', application_id)
            manifest.getroot().find('application').set('{http://schemas.android.com/apk/res/android}label',
                                                      'Java UI refresh type check')
            manifest_path = generated / 'AndroidManifest.xml'
            manifest.write(manifest_path, encoding='utf-8', xml_declaration=True)
            android_jar = args.sdk / 'platforms/android-35/android.jar'
            # -m/-J generate resource Java only. No -F archive, DEX, signing or APK assembly.
            run('android-resource-java', [args.sdk / 'build-tools/35.0.0/aapt', 'package', '-m',
                '--auto-add-overlay', '--custom-package', 'com.reversewindows.android',
                '--min-sdk-version', '26', '--target-sdk-version', '35', '-J', generated,
                '-M', manifest_path, '-S', source / 'android/app/src/main/res', '-I', android_jar])
            package = generated / 'com/reversewindows/android'
            package.mkdir(parents=True, exist_ok=True)
            (package / 'BuildConfig.java').write_text('package com.reversewindows.android;\n'
                'public final class BuildConfig {\n'
                '    public static final boolean DEBUG = false;\n'
                '    public static final boolean QRAM_LAB = true;\n'
                f'    public static final String APPLICATION_ID = {json.dumps(application_id)};\n'
                f'    public static final String VERSION_NAME = {json.dumps(version)};\n'
                f'    public static final int VERSION_CODE = {code};\n'
                f'    public static final String MUNDO_X_SHA = {json.dumps(mundo)};\n'
                '}\n')
            app_sources = sorted((source / 'android/app/src/main/java').rglob('*.java'))
            generated_sources = sorted(generated.rglob('*.java'))
            run('android-javac', [args.jdk / 'bin/javac', '--release', '17', '-encoding', 'UTF-8',
                                  '-cp', android_jar, '-d', android_classes, *app_sources, *generated_sources])
            report['android_typecheck'] = {'status': 'PASS', 'sdk': 35, 'java_release': 17,
                'application_sources': len(app_sources), 'generated_sources': len(generated_sources),
                'application_id': application_id, 'version_name': version, 'version_code': code,
                'mundo_x_commit': mundo, 'android_jar_sha256': digest(android_jar),
                'generated_sha256': {str(path.relative_to(output)): digest(path) for path in generated_sources},
                'runtime_executed': False, 'apk_built': False}
        run('javac', [args.jdk / 'bin/javac', '--release', '17', '-encoding', 'UTF-8',
                      '-d', classes, *sources])
        for test in TESTS:
            command = [args.jdk / 'bin/java', '-ea', '-cp', classes,
                       'com.reversewindows.android.' + test]
            if test == 'VmDiagnosticCheckpointTest':
                command.append(output / 'checkpoint-reports')
            text = run(test, command)
            markers = [line for line in text.splitlines() if '_PASS' in line]
            if not markers:
                raise RuntimeError(test + ' did not report a success marker')
            count = re.search(r'\bchecks=(\d+)\b', text)
            report['tests'].append({'name': test, 'status': 'PASS',
                                    'checks': int(count.group(1)) if count else None,
                                    'markers': markers})
        if args.benchmark:
            text = run('VmLiveTickerBench', [args.jdk / 'bin/java', '-ea', '-cp', classes,
                       'com.reversewindows.android.VmLiveTickerBench'])
            rows = [json.loads(line) for line in text.splitlines() if line.startswith('{')]
            if len(rows) != 1:
                raise RuntimeError('Expected one pure Java benchmark result')
            report['benchmark'] = rows[0]
        changed = set(git(source, 'diff', '--name-only', BASE_COMMIT).splitlines())
        changed.update(git(source, 'ls-files', '--others', '--exclude-standard').splitlines())
        changed.discard('')
        report['changed_paths_from_base'] = sorted(changed)
        allowed = lambda path: path.startswith(str(JAVA_DIR) + '/') and path.endswith('.java') or (
            path.startswith('tests/') and (path.endswith('.java') or path == 'tests/run_ui_refresh.py'))
        report['scope_unexpected_paths'] = sorted(path for path in changed if not allowed(path))
        report['native_jit_dependencies_unchanged'] = not report['scope_unexpected_paths']
        if report['scope_unexpected_paths']:
            raise RuntimeError('Changes outside the Java refresh/test scope: ' + ', '.join(report['scope_unexpected_paths']))
        report['status'] = 'PASS'
    except Exception as error:
        report['status'] = 'FAIL'
        report['error'] = str(error)
    finally:
        after = {str(path.relative_to(source)): digest(path) for path in tracked}
        report['source_unchanged_after_execution'] = after == before
        report['source_head_unchanged_after_execution'] = git(source, 'rev-parse', 'HEAD') == start_head
        if not report['source_unchanged_after_execution']:
            report['status'] = 'FAIL'
            report['changed_sources_during_execution'] = [path for path in before if before[path] != after[path]]
        report['finished_utc'] = datetime.datetime.now(datetime.timezone.utc).isoformat()
        (output / 'result.json').write_text(json.dumps(report, indent=2) + '\n')
        print(json.dumps({'status': report['status'], 'output': str(output / 'result.json'),
                          'source_unchanged': report['source_unchanged_after_execution'],
                          'error': report.get('error')}, indent=2))
    return 0 if report['status'] == 'PASS' else 1


if __name__ == '__main__':
    sys.exit(main())
