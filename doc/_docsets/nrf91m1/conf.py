#
# Copyright (c) 2026, Nordic Semiconductor ASA
#
# SPDX-License-Identifier: LicenseRef-Nordic-5-Clause

"""Sphinx configuration for the nRF91M1 Serial Modem docset.

This docset is a subset of the main docset: it reads the same sources from
:file:`doc/` and starts from :file:`doc/index_nrf91m1.rst`. The shared settings
live in :file:`doc/_docsets/conf_common.py`.

It is the only docset of the nrf91m1 publication, so it is hosted as a
document of its own, published from this docset directly and therefore without
a docset switcher. It has no version dropdown either: every push to
``v2-branch`` publishes it into ``2-branch``, and a push to ``v2-branch`` that
changes :file:`doc/nrf91m1/DOC_VERSION` also publishes it at the root of its
add-on directory. See ``PUBLICATIONS`` in :file:`doc/_utils/docsets.py`.

Add the pages that do not apply to the nRF91M1 to ``exclude_patterns`` below.
Excluded pages are never read, so an ``:ref:`` or ``:doc:`` link from an
included page to an excluded one becomes a warning. Turn such links into
intersphinx references to the main docset instead, for example
``:external+main:doc:`app/at_carrier```.
"""

import sys
from pathlib import Path

# Sphinx puts only this docset directory on sys.path; conf_common lives in the parent.
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from conf_common import *  # noqa: F401,F403
from conf_common import author, docsets, docset_exclude_patterns, docset_rst_epilog, \
    html_theme_options, docset_latex_documents, docset_html_context, \
    docset_latex_elements, docset_html_css_files, docset_theme_options
from pdf_revision import revision_for  # noqa: E402 — conf_common adds ``doc/_utils``

DOCSET = Path(__file__).resolve().parent.name

project, root_doc = docsets.ALL_DOCSETS[DOCSET]
rst_epilog = docset_rst_epilog(DOCSET)

# HTML sidebar (grey line under title): manual revision from doc/nrf91m1/DOC_VERSION.
version = release = revision_for(DOCSET)

exclude_patterns = docset_exclude_patterns(DOCSET) + [
    # Pages that do not apply to the nRF91M1 go here.
    "app/at_carrier.rst",
    "app/at_commands.rst",
    "app/at_softsim.rst",
    "app/README.rst",
    "app/sm_*.rst",
    "gsg_guide.rst",
    "lib/*.rst",
    "releases/*.rst",
    "samples/*.rst",
    "uart_configuration.rst",
]

latex_documents = docset_latex_documents(DOCSET)
latex_elements = docset_latex_elements(
    DOCSET, author_name=author, release_label=release
)

html_theme_options.update(docset_theme_options(DOCSET))
html_css_files = docset_html_css_files(DOCSET)
html_context = docset_html_context(DOCSET)

# Lets this docset link into the main docset with :external+main:. The main
# docset belongs to another publication, so such a link resolves to its hosted
# URL rather than to a sibling directory. The mapping is only available once
# the main docset has been built, which is why _scripts/build_docsets.py builds
# the docsets in order.
intersphinx_mapping = {}

_main_mapping = docsets.get_intersphinx_mapping(DOCSET, "main")
if _main_mapping:
    intersphinx_mapping["main"] = _main_mapping
