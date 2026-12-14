#!/bin/sh
# Regenerates MarathonSpatialStudio.xcodeproj from project.yml (XcodeGen). It links the DualSense adaptor first when a vendored
# copy is present (Scripts/link_tactile.sh), and includes it in the project only then (project.tactile.yml).
set -eu
cd "$(dirname "$0")/.."
Scripts/link_tactile.sh
if [ -f .tactile/Package.swift ]; then STUDIO_TACTILE_SPEC=YES; else STUDIO_TACTILE_SPEC=NO; fi
export STUDIO_TACTILE_SPEC
xcodegen generate --spec project.yml
echo "MarathonSpatialStudio.xcodeproj (DualSense adaptor: $STUDIO_TACTILE_SPEC)"
