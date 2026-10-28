#
# Copyright (c) 2026, Nordic Semiconductor ASA
#
# SPDX-License-Identifier: LicenseRef-Nordic-5-Clause

"""Sphinx configuration shared by all Serial Modem docsets.

Every docset has its own configuration directory next to this file. Those
configuration files import everything from this module and then set the few
values that differ between docsets. The reStructuredText sources are shared and
stay in :file:`doc/`.

Relative paths in a Sphinx configuration file resolve against the configuration
directory, which is no longer the source directory, so all paths here are
anchored to :file:`doc/` explicitly.
"""

from pathlib import Path
import os
import sys

from docutils import nodes
from sphinx.transforms.post_transforms import SphinxPostTransform
import west.manifest
import west.util

DOC_BASE = Path(__file__).absolute().parents[1]

sys.path.insert(0, str(DOC_BASE / "_extensions"))
sys.path.insert(0, str(DOC_BASE / "_utils"))

import docsets  # noqa: E402

# The Kconfig tree of the application and the Sphinx extensions of sdk-nrf and
# Zephyr are all needed to build these docs, and only the west workspace knows
# where they are.
try:
    manifest = west.manifest.Manifest.from_topdir()
except west.util.WestNotFound as err:
    raise RuntimeError(
        "The documentation build needs a west workspace in which this "
        "repository is the manifest repository."
    ) from err

SM_BASE = Path(manifest.repo_abspath)
NRF_BASE = Path(manifest.get_projects(["nrf"])[0].abspath)
ZEPHYR_BASE = Path(manifest.get_projects(["zephyr"])[0].abspath)

# options-from-kconfig comes from sdk-nrf, and the Kconfig domain that the
# :kconfig:option: role belongs to comes from Zephyr.
sys.path.insert(0, str(NRF_BASE / "doc" / "_extensions"))
sys.path.insert(0, str(ZEPHYR_BASE / "doc" / "_extensions"))

# Needed by options_from_kconfig extension which is not self contained
sys.path.insert(0, str(ZEPHYR_BASE / 'scripts'))

from sm_project_info import (
    get_manifest_revision,
    get_version_string,
    strip_v,
    build_rst_epilog,
)

# -- Project information -----------------------------------------------------
# https://www.sphinx-doc.org/en/master/usage/configuration.html#project-information

copyright = "2026, Nordic Semiconductor"
author = "Nordic Semiconductor"
version = release = os.environ.get("VERSION", "latest")

# -- Version information from west manifest ---------------------------------

NCS_VERSION              = get_manifest_revision(manifest, "nrf")
NCS_VERSION_NUMBER       = strip_v(NCS_VERSION)
TOOLCHAIN_NCS_ID         = NCS_VERSION
ADDON_RELEASE            = release

# Zephyr version — read from zephyr/VERSION (same format as sm/VERSION).
ZEPHYR_VERSION_NUMBER    = get_version_string(ZEPHYR_BASE / "VERSION")
ZEPHYR_VERSION           = f"v{ZEPHYR_VERSION_NUMBER}"

# -- General configuration ---------------------------------------------------
# https://www.sphinx-doc.org/en/master/usage/configuration.html#general-configuration

# AT commands contain '#' characters that must not be highlighted as comments.
# Disable the default syntax highlighter for all literal blocks (``::``).
highlight_language = "none"

extensions = [
    'sphinx.ext.intersphinx',
    'sphinx_tabs.tabs',
    'sphinx_togglebutton',
    'sphinxcontrib.jquery',
    'sphinx_copybutton',
    'options_from_kconfig',
    'zephyr.doxyrunner',
    'zephyr.doxybridge',
    'zephyr.kconfig',
    'sphinxcontrib.inkscapeconverter',
    'sm_project_info',
]

templates_path = [str(DOC_BASE / "_templates")]

# Directories that hold build output, tooling, or content copied verbatim, none
# of which Sphinx must read as source.
COMMON_EXCLUDE_PATTERNS = [
    "build",
    "_build_doxygen",
    "_build_sphinx",
    "_docsets",
    "_scripts",
    "_static",
    "_utils",
    "Thumbs.db",
    ".DS_Store",
]

# The zephyr.external_content extension must not be enabled here. Every page is
# already in doc/, which is the source directory the docsets are built from, and
# the extension deletes every file of its source directory that it did not copy
# there itself. With doc/ as both ends it empties _docsets/, _scripts/, _utils/,
# _extensions/, _static/ and _templates/ during the first Sphinx run, and the
# docsets built after that one fail with a missing conf.py.

# -- Options for doxyrunner plugin ---------------------------------------------

# The Doxygen output has to land inside the published HTML, so the build
# directory has to come from the script that drives sphinx-build. It cannot be
# read off sys.argv, because the HTML and the PDF build pass their arguments in
# a different order.
try:
    build_dir = os.environ["SM_DOC_BUILD_DIR"]
except KeyError as err:
    raise RuntimeError(
        "Build the documentation with doc/_scripts/build_docsets.py, which "
        "sets SM_DOC_BUILD_DIR."
    ) from err

# Only the directory that docsets.publish_dir() returns is uploaded, so the
# Doxygen HTML is placed in the publication of the main docset. Every docset
# writes the same output there, and Breathe reads the XML from the same place.
_doxyrunner_outdir = (
    docsets.publish_dir(Path(build_dir), docsets.publication_of("main")) / "doxygen"
)
doxyrunner_doxygen = os.environ.get("DOXYGEN_EXECUTABLE", "doxygen")
doxyrunner_projects = {
    "sm": {
        "doxyfile": SM_BASE / "doc" / "doxyfile.in",
        "outdir": _doxyrunner_outdir,
        "fmt": True,
        "fmt_vars": {
            "NRF_BASE": str(NRF_BASE),
            "SM_BASE": str(SM_BASE),
            "DOCSET_SOURCE_BASE": str(SM_BASE),
            "DOCSET_BUILD_DIR": str(_doxyrunner_outdir),
            "DOCSET_VERSION": release,
        },
    }
}

# -- Options for zephyr.doxybridge plugin ---------------------------------

doxybridge_projects = {"sm": doxyrunner_projects["sm"]["outdir"]}

# Options for options_from_kconfig ---------------------------------------------

options_from_kconfig_base_dir = SM_BASE
options_from_kconfig_zephyr_dir = ZEPHYR_BASE


# -- Options for HTML output -------------------------------------------------
# https://www.sphinx-doc.org/en/master/usage/configuration.html#options-for-html-output

html_theme = "sphinx_ncs_theme"
html_show_sphinx = False

html_theme_options = {
    "addons_url": "https://nrfconnect.github.io/ncs-app-index/",
    "bare_metal_url": "",
    "ncs_url": "https://nrfconnectdocs.nordicsemi.com/ncs/latest/nrf/index.html",
    "ncs_label": "nRF Connect SDK Docs",
    "logo_url": "https://docs.nordicsemi.com/",
}

html_static_path = [str(DOC_BASE / "_static")]

html_css_files = ['css/custom.css']

# The theme fetches versions.json from the version root, which is where the
# docset directories sit, so html_extra_path cannot deliver it. It is copied
# there by _scripts/build_docsets.py instead, and only for a publication that
# is hosted in several versions.

# -- Project-wide string substitutions ---------------------------------------
#
# Single source of truth for project-wide string substitutions (the tokens
# referenced in RST source as ``|name|``).
#
# Each entry is a ``(name, value)`` pair consumed by the
# ``sm_project_info`` extension, which:
#
#   1. Validates uniqueness of names at builder-init time.
#
#   2. Pre-expands ``|name|`` markers in raw RST source *before* docutils
#      parses it (via a ``source-read`` hook).  This makes substitutions
#      work uniformly everywhere, including inside ``code-block`` and
#      ``literalinclude`` bodies.
#
#   3. Is used here via ``build_rst_epilog`` to pre-expand the same
#      markers inside ``links.txt`` / ``shortcuts.txt`` URI targets before
#      the text is handed to Sphinx as ``rst_epilog``.  (Docutils does not
#      expand substitution references inside hyperlink target URIs.)
#
# List longer names before any name that is a substring of another to
# ensure the longer match is applied first (the surrounding ``|``
# delimiters already prevent overlap today, but the convention keeps the
# file robust against future marker-syntax changes).
#
# Add new substitutions here only — do not redefine them elsewhere.

SUBSTITUTIONS = [
    ("release_version",             ADDON_RELEASE),
    ("ncs_version_number",          NCS_VERSION_NUMBER),
    ("ncs_version",                 NCS_VERSION),
    ("toolchain_ncs_id",            TOOLCHAIN_NCS_ID),
    ("zephyr_version_number",       ZEPHYR_VERSION_NUMBER),
    ("zephyr_version",              ZEPHYR_VERSION),
]

# Consumed by the sm_project_info extension (source-read handler).
sm_substitutions = SUBSTITUTIONS

# -- Options for intersphinx --------------------------------------------------
#
# Hosted NCS inventories are published at nrfconnectdocs.nordicsemi.com.
# See https://www.sphinx-doc.org/en/master/usage/extensions/intersphinx.html

_NCS_DOCS_BASE = f"https://nrfconnectdocs.nordicsemi.com/ncs/{NCS_VERSION_NUMBER}"
_NCS_DOCS_STORAGE = f"https://ncsdoc.z6.web.core.windows.net/ncs/{NCS_VERSION_NUMBER}"

intersphinx_mapping = {
    docset: (f"{_NCS_DOCS_BASE}/{docset}/", f"{_NCS_DOCS_STORAGE}/{docset}/objects.inv")
    for docset in ("nrf", "nrfxlib", "zephyr", "kconfig", "mcuboot")
}

def docset_intersphinx_mapping(docset: str) -> dict[str, tuple[str, str]]:
    """Return the ``intersphinx_mapping`` for a docset.
    Extends the hosted |NCS| inventories with one entry per sibling docset, so
    that a page references another docset through the same ``<name>:`` prefix
    that ``nrf:`` and ``zephyr:`` use::

        :ref:`Configuration files <main:sm_config_files>`

    The same reference also has to work while the docset it points at is the
    one being built, which happens whenever a page is shared by several
    docsets. An inventory never describes the document it is generated from, so
    intersphinx cannot resolve that case and :func:`_resolve_own_docset` takes
    it over. This mapping therefore leaves out ``docset`` itself.

    Args:
        docset: Docset name.

    Returns:
        Value for the ``intersphinx_mapping`` configuration option.
    """

    mapping = dict(intersphinx_mapping)

    for name in docsets.ALL_DOCSETS:
        if name == docset:
            continue
        sibling = docsets.get_intersphinx_mapping(docset, name)
        # A docset that has not been built yet has no objects.inv, so only the
        # docsets that come earlier in ALL_DOCSETS can be referenced. That is
        # the order _scripts/build_docsets.py builds them in.
        if sibling:
            mapping[name] = sibling

    return mapping

# -- rst_epilog: pre-expanded links.txt + shortcuts.txt ----------------------

def docset_rst_epilog(docset: str) -> str:
    """Return the ``rst_epilog`` for a docset.

    Shared shortcut definitions live in :file:`shortcuts_common.txt`.
    Docset-specific replacements (for example ``|SM|``) live in
    :file:`shortcuts_<docset>.txt`.

    Args:
        docset: Docset name.

    Returns:
        Value for the ``rst_epilog`` configuration option.
    """

    return f"""
.. include:: /links.txt
.. include:: /shortcuts_common.txt
.. include:: /shortcuts_{docset}.txt
"""

# Roles belong in the prolog rather than the epilog, because a role has to be
# defined before the page uses it. Docutils names the class of the inline
# element after the role, which is what :file:`_static/css/custom.css` styles
# in the HTML and what ``\DUroleversionbadge`` in the LaTeX preamble styles in
# the PDF.
rst_prolog = """
.. role:: versionbadge
"""

# -- Options for LaTeX output -------------------------------------------------
#
# Every docset renders its own PDF from these settings. The only part that
# differs between them is latex_documents, which docset_latex_documents()
# below derives from the docset name.

latex_engine = 'xelatex'

latex_use_xindy = False

# 'colorrows' is required for the TableRowColorHeader setting below to apply.
latex_table_style = ['booktabs', 'colorrows']

# The notice types that the sphinxadmonition environment dispatches to. The
# seealso and todo directives are styled separately by Sphinx and are not used
# by these docs, so they are left out.
NOTICE_TYPES = ('note', 'hint', 'important', 'tip', 'attention', 'caution',
                'danger', 'error', 'warning')

# Fill of a notice panel, in the \definecolor syntax the sphinxsetup colour
# keys expect. Every type shares one fill except caution, which the reference
# sets apart with a darker one.
NOTICE_COLOR = '{RGB}{221,239,246}'
NOTICE_COLOR_OVERRIDES = {'caution': '{RGB}{200,215,222}'}


def notice_box_keys() -> list[str]:
    """Return the sphinxsetup keys that flatten the notices into one panel.

    Sphinx gives each notice type a fill, a border and, for the note-like
    ones, rounded corners of its own. The reference draws them all as a flat
    panel with square corners and no border, and gives them all the same fill
    apart from caution, so the keys are generated per type rather than
    repeated by hand.

    Returns:
        One ``sphinxsetup`` key per entry, for every type in
        :data:`NOTICE_TYPES`.
    """

    return [
        f'div.{notice}_{key}'
        for notice in NOTICE_TYPES
        for key in ('background-TeXcolor='
                    + NOTICE_COLOR_OVERRIDES.get(notice, NOTICE_COLOR),
                    'border-width=0pt',
                    'border-radius=0pt')
    ]


def notice_title_commands() -> str:
    """Return the LaTeX that prints a notice heading as bold body text.

    Since Sphinx 7.4 a heading goes in a coloured row of its own, with an icon
    and without the colon that the LaTeX writer appends to it. The reference
    runs it as bold text on the panel instead, colon included, so every
    ``\\sphinxstyle<type>title`` command is redefined. That is the hook Sphinx
    documents for this, and it leaves the title of a topic or a sidebar alone,
    which the underlying ``\\sphinxdotitlerow`` would not.

    Returns:
        One ``\\renewcommand`` per line, for every type in
        :data:`NOTICE_TYPES`.
    """

    return '\n'.join(
        rf'\renewcommand\sphinxstyle{notice}title[1]'
        r'{\noindent\sphinxstrong{#1}\par\nobreak\medskip}'
        for notice in NOTICE_TYPES
    )


def _latex_text(text: str) -> str:
    """Escape text for use in LaTeX macro definitions."""

    for char, replacement in (
        ("\\", r"\textbackslash{}"),
        ("&", r"\&"),
        ("%", r"\%"),
        ("$", r"\$"),
        ("#", r"\#"),
        ("_", r"\_"),
        ("{", r"\{"),
        ("}", r"\}"),
        ("~", r"\textasciitilde{}"),
        ("^", r"\textasciicircum{}"),
    ):
        text = text.replace(char, replacement)
    return text


# PDF front page: blue band with parameterized title lines (see
# :func:`latex_title_page_preamble`).
LATEX_MAKETITLE = r"""
\makeatletter
\let\sphinxrestorepageanchorsetting\relax
\ifHy@pageanchor\def\sphinxrestorepageanchorsetting{\Hy@pageanchortrue}\fi
\hypersetup{pageanchor=false}
\begin{titlepage}
  \begingroup
    \def\endgraf{ }\def\and{\& }%
    \pdfstringdefDisableCommands{\def\\{, }}%
    \hypersetup{pdfauthor={\@author}, pdftitle={\@title}}%
  \endgroup
  % The band bleeds off the left paper edge, which sits 1in+\oddsidemargin
  % outside the text block. \makebox keeps the line exactly \linewidth wide so
  % the overhang does not report an overfull box. \fboxsep becomes the band's
  % inner padding, keeping the title clear of the paper edge, and the minipage
  % is sized so the band itself stays 0.90\paperwidth by 0.32\paperheight.
  \begingroup
    \setlength{\fboxsep}{16mm}%
    \setlength{\nordicbandwidth}{\dimexpr0.90\paperwidth-2\fboxsep\relax}%
    \setlength{\nordicbandheight}{\dimexpr0.32\paperheight-2\fboxsep\relax}%
    \noindent\makebox[\linewidth][l]{%
      \hspace*{\dimexpr-1in-\oddsidemargin\relax}%
      \colorbox{nordicblue}{%
        \begin{minipage}[t][\nordicbandheight][b]{\nordicbandwidth}
          \sffamily\color{white}
          {\Huge\raggedright\hyphenpenalty=10000\exhyphenpenalty=10000
           \nordicPdfBandTitle\par}
          \vspace{2.5em}
          \begin{flushright}
            {\Large\bfseries\leavevmode\nordicPdfBandLineTwo\par}
            \nordicPrintPdfBandLineThree
          \end{flushright}
        \end{minipage}%
      }%
    }%
  \endgroup
  \vfill
  % logo.png surrounds the artwork with white padding, so the drawn logo is
  % only 0.82 of the file height: 35mm here renders it about 28mm tall, the
  % size in the reference. The negative kern carries it past the 1in text
  % margin so it ends about 13mm from the paper's right edge.
  \noindent\makebox[\linewidth][r]{%
    \includegraphics[height=35mm]{logo.png}\hspace*{-14mm}%
  }
\end{titlepage}
\setcounter{footnote}{0}%
\let\thanks\relax\let\maketitle\relax
\clearpage
\ifdefined\sphinxbackoftitlepage\sphinxbackoftitlepage\fi
\if@openright\cleardoublepage\else\clearpage\fi
\sphinxrestorepageanchorsetting
\makeatother
"""


def _latex_band_line_three(lines: list[str], text: str | None) -> None:
    """Append LaTeX for the optional third title-page band line."""

    if text:
        lines.append(r"\nordicbandhaslinethreetrue")
        lines.append(
            rf"\newcommand{{\nordicPdfBandLineThree}}{{{_latex_text(text)}}}"
        )
    else:
        lines.append(r"\nordicbandhaslinethreefalse")


def latex_title_page_preamble(
    docset: str,
    *,
    author_name: str,
    release_label: str,
) -> str:
    """Return LaTeX macros for the PDF front page of a docset.

    Text comes from :data:`docsets.PDF_TITLES` and
    :data:`docsets.PDF_GUIDE_TITLES`. When the guide title is empty, the
    bottom-right lines use ``author_name`` and ``release_label``.

    Args:
        docset: Docset name.
        author_name: Author string for the second band line.
        release_label: Release string for the third band line when no guide
            title is configured.

    Returns:
        LaTeX code appended to the shared preamble.
    """

    title = _latex_text(docsets.PDF_TITLES[docset])
    guide = docsets.PDF_GUIDE_TITLES.get(docset, "")
    lines = [rf"\newcommand{{\nordicPdfBandTitle}}{{{title}}}"]

    if guide:
        lines.append(
            rf"\newcommand{{\nordicPdfBandLineTwo}}{{{_latex_text(guide)}}}"
        )
        _latex_band_line_three(lines, docsets.pdf_band_release(docset))
    else:
        lines.append(
            rf"\newcommand{{\nordicPdfBandLineTwo}}{{{_latex_text(author_name)}}}"
        )
        _latex_band_line_three(lines, release_label or None)

    return "\n" + "\n".join(lines) + "\n"


def docset_latex_elements(
    docset: str,
    *,
    author_name: str,
    release_label: str,
) -> dict:
    """Return the LaTeX builder options for a docset.

    Args:
        docset: Docset name.
        author_name: Author string for the PDF title page.
        release_label: Release string for the PDF title page.

    Returns:
        Value for the ``latex_elements`` configuration option.
    """

    elements = dict(latex_elements)
    elements["preamble"] = elements["preamble"] + latex_title_page_preamble(
        docset,
        author_name=author_name,
        release_label=release_label,
    )
    return elements


latex_elements = {
    'papersize': 'a4paper',
    'pointsize': '11pt',
    # Sphinx's xelatex default is FreeSerif; Open Sans is closer to the Nordic
    # template. Keep the defaults as fallback so builds work without the font.
    'fontpkg': r"""
\IfFontExistsTF{Open Sans}
  {\setmainfont{Open Sans}\setsansfont{Open Sans}}
  {\setmainfont{FreeSerif}\setsansfont{FreeSans}}
\IfFontExistsTF{DejaVu Sans Mono}
  {\setmonofont{DejaVu Sans Mono}}
  {\setmonofont{FreeMono}}
""",
    # Sphinx defaults to the Bjarne fncychap style, which is what prints the
    # "Chapter" label above the title. The preamble styles the heads instead.
    'fncychap': '',
    # 'oneside' drops the blank verso pages; 'openany' lets chapters start on
    # either side instead of forcing them onto a right-hand page.
    'extraclassoptions': 'openany,oneside',
    # Sphinx frames code blocks in a 0.4pt rule over white with 3pt rounded
    # corners; the Nordic style is a flat grey panel with no border, so
    # verbatimwithframe drops the rule outright. That key deliberately leaves
    # the corner radius alone, because a rounded corner still shows once the
    # panel has a background, so pre_border-radius has to square the panel off
    # separately. The framed package stays in use either way, because that is
    # what paints the background. pre_TeXcolor is the text colour, and it
    # reaches the whole block because the preamble below stops Pygments from
    # colouring any token; on its own it would only catch the tokens that
    # highlighting leaves alone. Padding measured off the reference is about
    # 11pt left of the text and 9pt above it, and one key covers all four
    # sides. The verbatim* keys blank out the red visible-space and hook-arrow
    # markers Sphinx prints where it wraps a long line, which the reference
    # does not show either.
    # By default a code-block line only breaks at a space or at ASCII
    # punctuation, so a long run of letters and digits with no break point
    # overflows the grey panel into the margin. verbatimforcewraps lets Sphinx
    # fall back to breaking such a line at any character, and maxoverfull=0
    # applies that fallback as soon as the line is wider than the panel rather
    # than tolerating the default three characters of overhang.
    # notice_box_keys() adds the notice panels. Their headings need LaTeX and
    # are in the preamble instead.
    'sphinxsetup': ','.join([
        'TableRowColorHeader={RGB}{0,162,198}',
        'VerbatimColor={RGB}{240,240,240}',
        'pre_TeXcolor={RGB}{112,112,112}',
        'verbatimwithframe=false',
        'pre_border-radius=0pt',
        'verbatimsep=10pt',
        'verbatimvisiblespace={}',
        'verbatimcontinued={}',
        'verbatimforcewraps=true',
        'verbatimmaxoverfull=0',
        *notice_box_keys(),
    ]),
    'maketitle': LATEX_MAKETITLE,
    "preamble": r"""
\usepackage{sectsty}
\usepackage{etoolbox}

\definecolor{nordicblue}{RGB}{0,162,198}

% Title page band geometry, computed in \sphinxmaketitle from \fboxsep.
\newlength{\nordicbandwidth}
\newlength{\nordicbandheight}
\newif\ifnordicbandhaslinethree
\nordicbandhaslinethreefalse
\newcommand{\nordicPrintPdfBandLineThree}{%
  \ifnordicbandhaslinethree
    \vspace{0.4em}%
    {\large\leavevmode\nordicPdfBandLineThree\par}%
  \fi
}

% hyperref is already loaded at this point, so these settings win. Without
% colorlinks it frames every link with a border instead of tinting the text.
\hypersetup{colorlinks=true, allcolors=nordicblue, pdfborder={0 0 0}}

% Contents entries are hyperlinks, so linkcolor is what colours them, and the
% class numbers these pages in roman. Sphinx runs this hook inside the group
% around \tableofcontents and restores arabic numbering after it, so both
% overrides stay confined to the contents pages. Emptying \thepage would
% otherwise leave hyperref writing a "page." destination per page, so its
% page anchors go too.
\makeatletter
\g@addto@macro\sphinxtableofcontentshook{%
  \hypersetup{linkcolor=black, pageanchor=false}%
  \pagenumbering{gobble}%
}
\makeatother

% Chapter heads need the number and title on one line, which means replacing
% the macro the class provides rather than tinting it with \chapterfont.
% Open Sans SemiBold where the system has it, plain regular weight otherwise:
% the heads are blue already, so bold adds nothing.
\IfFontExistsTF{Open Sans SemiBold}
  {\newfontfamily\nordicheadingfont{Open Sans SemiBold}}
  {\newcommand{\nordicheadingfont}{\mdseries}}
\makeatletter
\newcommand{\nordicchapterhead}[1]{%
  \vspace*{50\p@}%
  {\parindent\z@\raggedright\normalfont\sffamily\nordicheadingfont
   \Huge\color{nordicblue}%
   \interlinepenalty\@M
   #1\par\nobreak
   \vskip 40\p@}%
}
% \@chapapp is the "Chapter" label; dropping it leaves "1<gap>Title".
% After \nordicStartAppendices the number is a letter and the head reads
% "Appendix A: Title". Sections then number as A.1, A.1.1, following secnumdepth.
\newif\ifnordicinappendix
% \appendix resets the chapter counter, so it runs only for the first appendix;
% every later page that calls this continues with B, C, ...
\newcommand{\nordicStartAppendices}{%
  \ifnordicinappendix\else
    \appendix
    \nordicinappendixtrue
  \fi
}
\renewcommand{\@makechapterhead}[1]{%
  \nordicchapterhead{%
    \ifnum\c@secnumdepth>\m@ne
      \ifnordicinappendix
        \appendixname~\thechapter:\hskip0.5em
      \else
        \thechapter\hskip0.75em
      \fi
    \fi
    #1}%
}
% Unnumbered chapters, such as the contents and index heads.
\renewcommand{\@makeschapterhead}[1]{\nordicchapterhead{#1}}

% Unnumbered chapters for front matter such as the revision history. Appendices
% are lettered instead, see \nordicStartAppendices. A page brackets its content with
% these two macros in .. raw:: latex blocks; the first must come before the
% page title because \chapter reads secnumdepth when it runs. The heading
% macro above already drops the number when secnumdepth is -1, and \chapter
% still lists the title in the contents. The depth is saved and restored
% instead of hard-coded because Sphinx raises it when tocdepth or numfig
% require it.
\newcount\nordic@savedsecnumdepth
\newcommand{\nordicNoChapterNumbers}{%
  \global\nordic@savedsecnumdepth=\c@secnumdepth
  \setcounter{secnumdepth}{-1}%
}
\newcommand{\nordicRestoreChapterNumbers}{%
  \setcounter{secnumdepth}{\the\nordic@savedsecnumdepth}%
}

% Keep the sections of one page out of the contents. The Sphinx :tocdepth:
% field does not do this in the PDF, because LaTeX uses the one set by the root
% document. These macros are written into the .toc file, so the depth changes
% while the contents are typeset, between the entries of the surrounding pages.
\newcount\nordic@savedtocdepth
\newcommand{\nordicHideSectionsInToc}{%
  \addtocontents{toc}{\protect\nordicTocSaveAndLimit}%
}
\newcommand{\nordicShowSectionsInToc}{%
  \addtocontents{toc}{\protect\nordicTocRestore}%
}
\newcommand{\nordicTocSaveAndLimit}{%
  \global\nordic@savedtocdepth=\c@tocdepth
  \setcounter{tocdepth}{0}%
}
\newcommand{\nordicTocRestore}{%
  \setcounter{tocdepth}{\the\nordic@savedtocdepth}%
}

% sphinxmanual.cls sets the section number box in the contents to 2.6em from
% \sphinxtableofcontentshook, which runs when the contents are typeset and so
% overrides anything defined directly in the preamble. A number such as 16.13
% nearly fills that box, so the title touches it. The widths are therefore set
% from the same hook, appended after the class definition. The indent of each
% level is unchanged and only the space reserved for its number grows.
\g@addto@macro\sphinxtableofcontentshook{%
  \renewcommand*\l@section{\@dottedtocline{1}{1.5em}{3.2em}}%
  %\renewcommand*\l@subsection{\@dottedtocline{2}{4.1em}{4.2em}}%
  \renewcommand*\l@subsubsection{\@dottedtocline{3}{7.0em}{5.2em}}%
}
\makeatother

\sectionfont{\color{nordicblue}}
\subsectionfont{\color{nordicblue}}

% \fancypagestyle replaces a style outright, so Sphinx's page numbers and
% running heads are restated here alongside the footer logo. 'normal' covers
% body pages and 'plain' the contents pages; the title page uses 'empty' and
% therefore has no footer at all.
\makeatletter
\newcommand{\nordicfooterlogo}{\includegraphics[height=10mm]{logo.png}}
% A 10mm logo is taller than the default footer skip, which fancyhdr warns
% about, so reserve enough room for it.
\setlength{\footskip}{34pt}
\fancypagestyle{normal}{
  \fancyhf{}
  \fancyfoot[C]{{\py@HeaderFamily\thepage}}
  \fancyfoot[R]{\nordicfooterlogo}
  \fancyhead[L]{{\py@HeaderFamily\py@release}}
  \fancyhead[R]{{\py@HeaderFamily\leftmark}}
  % \leftmark carries whatever \chaptermark marked. fancyhdr's stock version
  % uppercases the title and prefixes it with "Chapter N.", so it is replaced
  % with the bare title. The parameter is doubled because this whole body is
  % stored as the \ps@normal macro.
  \renewcommand{\chaptermark}[1]{\markboth{##1}{}}
  \renewcommand{\headrulewidth}{0.4pt}
  \renewcommand{\footrulewidth}{0.4pt}
}
\fancypagestyle{plain}{
  \fancyhf{}
  \fancyfoot[C]{{\py@HeaderFamily\thepage}}
  \fancyfoot[R]{\nordicfooterlogo}
  \renewcommand{\headrulewidth}{0pt}
  \renewcommand{\footrulewidth}{0.4pt}
}
\makeatother

% A parsed-literal block is emitted as sphinxalltt, which is plain alltt with
% no box, so it misses the grey panel that VerbatimColor gives a code block.
% Give it an equivalent panel. 'snugshade*' comes from the framed package that
% Sphinx already loads for warning-style admonitions: it fills the current
% text width, draws no rule and permits a page break inside. It is the variant
% that keeps the panel aligned with the surrounding list indentation, which
% every parsed-literal here relies on, and it takes its padding from \fboxsep,
% matched to verbatimsep above. Hooking the environment from outside leaves
% upstream's catcode setup untouched, and \begingroup keeps \fboxsep out of the
% surrounding text, since the hook runs before the environment opens its own
% group. Sphinx colours nothing in a sphinxalltt, so pre_TeXcolor does not
% reach a parsed-literal and the hook has to set the same grey itself. Both
% values have to stay in step with their code-block counterparts.
%
% \begingroup alone does not hold the grey, because framed.sty collects the
% panel and re-emits it, which loses the colour pop that closes the group and
% leaves the body text after the block grey. \color@begingroup and
% \color@endgroup balance the pushes and pops across that rebuilding, and are
% what Sphinx itself uses around every framed panel it draws, calling it an
% upstream framed.sty bug. The colour has to be set inside that pair, and the
% pair inside the panel. Both commands are internal, hence \makeatletter.
\definecolor{nordiccodebg}{RGB}{240,240,240}
\definecolor{nordiccodetext}{RGB}{112,112,112}
\makeatletter
\BeforeBeginEnvironment{sphinxalltt}{%
  \begingroup
    \colorlet{shadecolor}{nordiccodebg}%
    \setlength{\fboxsep}{10pt}%
    \begin{snugshade*}%
    \color@begingroup
    \color{nordiccodetext}%
}
\AfterEndEnvironment{sphinxalltt}{%
    \color@endgroup
    \end{snugshade*}%
  \endgroup
}
\makeatother

% The reference prints code examples as plain text, so the PDF drops the
% syntax highlighting Sphinx applies by default. Highlighting also misreads
% these examples: the console, shell and Python lexers all read '#' as the
% start of a comment, so an AT command such as AT#XSOCKET=0 comes out teal and
% italic from the '#' onwards. \PYG is the macro Pygments wraps around every
% token, taking the token type and then the text; keeping only the text leaves
% the whole block upright and in the grey set above, which is also what a
% parsed-literal gets, since that never goes through Pygments. It comes from
% sphinxhighlight.sty, so the redefinition waits for the start of the document
% rather than depending on when Sphinx loads that package. This is a LaTeX
% element, so the HTML keeps its highlighting.
\AtBeginDocument{\def\PYG#1#2{#2}}

% Inline version badge, which the versionbadge role of rst_prolog produces.
% Sphinx writes a custom role as \DUrole{<role>}{<text>}, and its style package
% calls \DUrole<role> whenever that command exists, so this is the whole PDF
% side of the role. Leaving it out would print the text unstyled rather than
% break the build. tcolorbox draws the rounded outline that
% _static/css/custom.css gives the badge in the HTML.
\usepackage{tcolorbox}
\definecolor{nordicfall}{RGB}{222,130,59}
\newtcbox{\nordicversionbadge}{on line, arc=2pt, boxrule=0.4pt, boxsep=0pt,
  left=4pt, right=4pt, top=2pt, bottom=2pt,
  colframe=nordicfall, colback=white, coltext=nordicfall}
\protected\def\DUroleversionbadge#1{\nordicversionbadge{\small #1}}

% Notice headings, generated because there is one command per notice type. The
% panels themselves come from the sphinxsetup keys above.
""" + notice_title_commands() + "\n",
}

latex_logo = str(DOC_BASE / "images" / "logo.png")

figure_align = 'H'

class RemoveLocalContents(SphinxPostTransform):
    """Drop the per-page ``.. contents::`` topics from the PDF.

    The PDF opens with a full table of contents, so a second one at the head
    of every section only repeats it. HTML keeps them.
    """

    default_priority = 800
    formats = ('latex',)

    def run(self, **kwargs):
        for node in list(self.document.findall(nodes.topic)):
            if 'contents' in node['classes']:
                node.parent.remove(node)

def _resolve_own_docset(app, env, node, contnode):
    """Resolve a cross-docset reference that names the docset being built.

    Pages shared by several docsets reference the other docsets by prefix, for
    example ``:ref:`Configuration files <main:sm_config_files>```. Such a page
    is also read by the docset it points at, and there the target is part of
    the document being built. Intersphinx cannot resolve that, because an
    inventory never describes the document it is generated from, so the prefix
    is dropped here and the reference handed to the domain that owns it.

    Args:
        app: Sphinx application.
        env: Build environment.
        node: The ``pending_xref`` that no domain could resolve.
        contnode: Node holding the link text.

    Returns:
        Resolved reference node, or ``None`` to leave the target to the
        remaining ``missing-reference`` handlers.
    """

    docset = app.config.html_theme_options.get("docset")
    if not docset:
        return None

    prefix = f"{docset}:"
    target = node.get("reftarget", "")
    if not target.startswith(prefix):
        return None

    node = node.deepcopy()
    node["reftarget"] = target.removeprefix(prefix)

    domain = env.get_domain(node.get("refdomain") or "std")
    return domain.resolve_xref(
        env, node.get("refdoc", ""), app.builder,
        node["reftype"], node["reftarget"], node, contnode,
    )

def _resolve_own_docset(app, env, node, contnode):
    """Resolve a cross-docset reference that names the docset being built.

    Pages shared by several docsets reference the other docsets by prefix, for
    example ``:ref:`Configuration files <main:sm_config_files>```. Such a page
    is also read by the docset it points at, and there the target is part of
    the document being built. Intersphinx cannot resolve that, because an
    inventory never describes the document it is generated from, so the prefix
    is dropped here and the reference handed to the domain that owns it.

    Args:
        app: Sphinx application.
        env: Build environment.
        node: The ``pending_xref`` that no domain could resolve.
        contnode: Node holding the link text.

    Returns:
        Resolved reference node, or ``None`` to leave the target to the
        remaining ``missing-reference`` handlers.
    """

    docset = app.config.html_theme_options.get("docset")
    if not docset:
        return None

    prefix = f"{docset}:"
    target = node.get("reftarget", "")
    if not target.startswith(prefix):
        return None

    node = node.deepcopy()
    node["reftarget"] = target.removeprefix(prefix)

    domain = env.get_domain(node.get("refdomain") or "std")
    return domain.resolve_xref(
        env, node.get("refdoc", ""), app.builder,
        node["reftype"], node["reftarget"], node, contnode,
    )


def setup(app):
    app.add_post_transform(RemoveLocalContents)
    # Lower priority than the intersphinx handler, which defaults to 500, so
    # that the prefix is stripped before intersphinx looks for an inventory of
    # the docset being built. There is none, by construction.
    app.connect("missing-reference", _resolve_own_docset, priority=400)

    from kapa import add_kapa_search

    add_kapa_search(app)

    app.connect("missing-reference", _resolve_own_docset, priority=400)

def docset_exclude_patterns(docset: str) -> list[str]:
    """Return the exclude patterns for a docset.

    The sources are shared, so each docset must exclude the home pages that
    belong to the other docsets. Otherwise they end up outside of any toctree.

    Args:
        docset: Docset name.

    Returns:
        Value for the ``exclude_patterns`` configuration option.
    """

    return COMMON_EXCLUDE_PATTERNS + [
        f"{home}.rst"
        for name, (_, home) in docsets.ALL_DOCSETS.items()
        if name != docset
    ]


# The header button that leads out of a docset, which is the only way to reach
# another publication from the navigation: the docset it points at, its label
# while the header shows long labels, and its label while the header shows
# short ones. The theme renders this button from the addons_url option and
# hardcodes both labels, so :file:`_templates/layout.html` rewrites them from
# the html_context entries that :func:`docset_html_context` adds. A docset that
# is absent keeps the nRF Connect SDK Add-ons link of the theme.
HEADER_LINKS = {
    "main": ("nrf91m1", "nRF91M1 AT commands", "nRF91M1"),
    "nrf91m1": ("main", "Serial Modem", "Serial Modem"),
}


def docset_theme_options(docset: str) -> dict:
    """Return the theme options that identify a docset.

    The docset switcher is limited to the publication of the docset, because
    the theme links it to a sibling directory, which only reaches a docset of
    the same publication. The header button of :data:`HEADER_LINKS` is what
    leads to the other publication instead.

    Args:
        docset: Docset name.

    Returns:
        Dictionary to merge into the ``html_theme_options`` configuration
        option.
    """

    options = {"docset": docset, "docsets": docsets.publication_docsets(docset)}

    link = HEADER_LINKS.get(docset)
    if link:
        options["addons_url"] = docsets.home_url(link[0])

    return options


def docset_html_css_files(docset: str) -> list[str]:
    """Return the style sheets of a docset.

    Args:
        docset: Docset name.

    Returns:
        Value for the ``html_css_files`` configuration option.
    """

    files = list(html_css_files)
    publication = docsets.publication_of(docset)
    if not docsets.versions_file(publication):
        files.append("css/no_version_switcher.css")
    if docsets.PUBLICATIONS[publication].docset_at_root:
        files.append("css/no_docset_switcher.css")

    return files


def docset_html_context(docset: str) -> dict:
    """Return the ``html_context`` additions for a docset.

    Exposes the per-docset PDF filename so that Jinja2 templates can link to
    the correct PDF without hardcoding a name that is only valid for one
    docset, and the header button of :data:`HEADER_LINKS`, which
    :file:`_templates/layout.html` has to find and relabel.

    Args:
        docset: Docset name.

    Returns:
        Dictionary to merge into the ``html_context`` configuration option.
    """

    context = {}

    # An HTML-only build, such as a pull request preview, has no PDF to link to,
    # so the template leaves the "Download PDF" button out when this is missing.
    if os.environ.get("DOC_BUILD_PDF", "1") != "0":
        context["pdf_filename"] = f"{docsets.pdf_stem(docset)}.pdf"

    link = HEADER_LINKS.get(docset)
    if link:
        target, long_label, short_label = link
        context["header_link"] = {
            "url": docsets.home_url(target),
            "long": long_label,
            "short": short_label,
        }

    return context


def docset_latex_documents(docset: str) -> list[tuple[str, str, str, str, str]]:
    """Return the LaTeX documents of a docset.

    A docset covers a different set of pages than the others and starts from
    its own home page, so each one is a document of its own and needs a Sphinx
    run of its own. The file name is the same for all of them because
    :file:`_scripts/build_docsets.py` builds every docset into its own
    directory, and because the "Download PDF" link of
    :file:`_templates/breadcrumbs.html` is shared by all pages.

    Args:
        docset: Docset name.

    Returns:
        Value for the ``latex_documents`` configuration option.
    """

    _, home = docsets.ALL_DOCSETS[docset]
    pdf_filename = docsets.pdf_stem(docset)
    pdf_title = docsets.pdf_document_title(docset)

    return [(home, f"{pdf_filename}.tex", pdf_title, author, "manual")]
