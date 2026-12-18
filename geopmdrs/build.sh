#!/bin/bash
#  Copyright (c) 2015 - 2026 Intel Corporation
#  SPDX-License-Identifier: BSD-3-Clause
#

set -ex

# Create VERSION file
if [[ ! -e VERSION ]]; then
    if ! version=$(python3 -c "from setuptools_scm import get_version; print(get_version('..'))"); then
        echo "WARNING:  VERSION file does not exist and setuptools_scm failed, setting version to 0.0.0" 1>&2
        version=0.0.0
    fi
    echo "${version}" | sed -e 's|.dev|-dev|' > VERSION
fi
# Same Debian version that cargo-deb derives from a semver package version
deb_version="$(sed -e 's|-|~|' VERSION)-1"
cargo vendor --locked
cargo deb --locked --deb-version "${deb_version}"
