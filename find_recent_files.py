#!/usr/bin/env python3
"""Walk a directory tree and print files modified in the last 12 months."""

import os
import sys
import time
from datetime import datetime, timedelta

def find_recent_files(root, months=12):
    cutoff = datetime.now() - timedelta(days=months * 30)
    cutoff_ts = cutoff.timestamp()

    for dirpath, dirnames, filenames in os.walk(root):
        # Skip hidden directories
        dirnames[:] = [d for d in dirnames if not d.startswith('.')]
        for filename in filenames:
            filepath = os.path.join(dirpath, filename)
            try:
                mtime = os.path.getmtime(filepath)
                if mtime >= cutoff_ts:
                    mod_date = datetime.fromtimestamp(mtime).strftime('%Y-%m-%d %H:%M')
                    print(f"{mod_date}  {filepath}")
            except (OSError, PermissionError):
                pass

if __name__ == '__main__':
    root = sys.argv[1] if len(sys.argv) > 1 else '.'
    if not os.path.isdir(root):
        print(f"Error: '{root}' is not a directory", file=sys.stderr)
        sys.exit(1)
    find_recent_files(root)
