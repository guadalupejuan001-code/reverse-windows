#!/usr/bin/env python3
"""Fetch exact, unmodified AOSP 15 org.json sources for host tests.

Only annotation declarations absent from a host JDK are supplied locally; these
carry metadata and implement no JSON behavior. Android APKs use platform org.json.
"""
import argparse
import base64
import hashlib
import json
from pathlib import Path
import urllib.request

TAG = 'refs/tags/android-15.0.0_r1'
BASE = 'https://android.googlesource.com/platform/libcore/+/' + TAG + '/'
FILES = {
    'org/json/JSON.java': ('json/src/main/java/org/json/JSON.java', 'a2cc5e4bf64bfe3edd73c6a14409f3200640454051d9947ee79f16a2396a19b1'),
    'org/json/JSONArray.java': ('json/src/main/java/org/json/JSONArray.java', '24f10dbe57a9228b8aec8a891355c26285e7fc4e070a2f826a080300e3ca4180'),
    'org/json/JSONException.java': ('json/src/main/java/org/json/JSONException.java', '26e10aae9c209dabbc8f15b4156fe9fdc87f5d9d2cb2d2f078b475a61ba0df7d'),
    'org/json/JSONObject.java': ('json/src/main/java/org/json/JSONObject.java', 'b7770e43fdad8415e8f5c37a7dc06a7c1ffb3a16c557887ded1479f3116c868f'),
    'org/json/JSONStringer.java': ('json/src/main/java/org/json/JSONStringer.java', '8772ac80610cd62e906330152b09864c471a0921f199f4b9d670d98050e3d86c'),
    'org/json/JSONTokener.java': ('json/src/main/java/org/json/JSONTokener.java', '744c9ffb50c2472d7269c8d64a7d8331ea1a1691fb6536619ac9590e9ebbbd4b'),
    'libcore/util/NonNull.java': ('luni/src/main/java/libcore/util/NonNull.java', '19eee3050c24b49b3e14d100e2edabc4279dbc7ef8a3af6cddfb4e573c60229c'),
    'libcore/util/Nullable.java': ('luni/src/main/java/libcore/util/Nullable.java', '5c7e081f6e04b46910e4aea91a93bb10659061f4693255bb93c2faec663f9756'),
}
ANNOTATIONS = {
    'android/compat/annotation/UnsupportedAppUsage.java': '''package android.compat.annotation;
@java.lang.annotation.Retention(java.lang.annotation.RetentionPolicy.CLASS)
public @interface UnsupportedAppUsage {}
''',
    'android/annotation/SystemApi.java': '''package android.annotation;
@java.lang.annotation.Retention(java.lang.annotation.RetentionPolicy.CLASS)
public @interface SystemApi {
    enum Client { PRIVILEGED_APPS, MODULE_LIBRARIES, SYSTEM_SERVER }
    Client client() default Client.PRIVILEGED_APPS;
}
''',
    'libcore/api/IntraCoreApi.java': '''package libcore.api;
@java.lang.annotation.Retention(java.lang.annotation.RetentionPolicy.CLASS)
public @interface IntraCoreApi {}
''',
}


def prepare(root):
    root.mkdir(parents=True, exist_ok=True)
    evidence = {'source': 'AOSP libcore official', 'tag': TAG,
                'org_json_behavior_modified': False, 'json_test_double': False, 'files': [],
                'host_annotation_declarations': list(ANNOTATIONS)}
    for target, (path, expected) in FILES.items():
        file = root / target
        url = BASE + path + '?format=TEXT'
        if file.exists():
            raw = file.read_bytes()
        else:
            with urllib.request.urlopen(url, timeout=30) as response:
                raw = base64.b64decode(response.read())
        actual = hashlib.sha256(raw).hexdigest()
        if actual != expected:
            raise RuntimeError('Unexpected AOSP source hash: ' + target)
        file.parent.mkdir(parents=True, exist_ok=True)
        file.write_bytes(raw)
        evidence['files'].append({'file': target, 'url': url, 'sha256': actual})
    for target, content in ANNOTATIONS.items():
        file = root / target
        file.parent.mkdir(parents=True, exist_ok=True)
        file.write_text(content)
    (root / 'host-runtime-provenance.json').write_text(json.dumps(evidence, indent=2) + '\n')
    return evidence


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--output', required=True, type=Path)
    args = parser.parse_args()
    print(json.dumps(prepare(args.output.resolve()), indent=2))
