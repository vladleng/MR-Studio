"""Explicit diagnostic EXE opt-in; never replaces ordinary functional checks."""
import json
import os
import re
import subprocess
from design_scope import scope_for_event


def requested(event_name, event, environ):
    if environ.get('GITHUB_WORKFLOW') != 'Windows JUCE GUI compile':
        return False  # Reusable Release calls retain their original job contract.
    if event_name == 'pull_request':
        pr = event['pull_request']
        return bool(pr['head']['repo']['full_name'] == environ['GITHUB_REPOSITORY']
                    and pr['base']['ref'] == 'main'
                    and re.match(r'^\[design-ui\](?:\s|$)', pr['title']))
    return event_name == 'workflow_dispatch' and environ.get('REQUEST_DESIGN_EXE') == 'true'


def main():
    with open(os.environ['GITHUB_EVENT_PATH'], encoding='utf-8') as file:
        event = json.load(file)
    enabled = requested(os.environ['GITHUB_EVENT_NAME'], event, os.environ)
    if enabled and os.environ['GITHUB_EVENT_NAME'] == 'workflow_dispatch':
        # A manual UI-only request cannot bypass the normal route for functional work.
        head = subprocess.check_output(['git', 'rev-parse', 'HEAD'], text=True).strip()
        base = subprocess.check_output(['git', 'rev-parse', 'origin/main'], text=True).strip()
        if scope_for_event({'before': base}, head) not in {'design-assets', 'design-ui'}:
            raise ValueError('Manual design EXE requires a design-only branch; use normal checks for this diff')
    with open(os.environ['GITHUB_OUTPUT'], 'a', encoding='utf-8') as file:
        file.write(f'enabled={str(enabled).lower()}\n')
    print(f'Diagnostic design EXE: {enabled}; ordinary diff checks remain independent')


if __name__ == '__main__':
    main()
