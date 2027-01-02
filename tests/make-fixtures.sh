#!/bin/sh
# Rebuilds tests/fixtures (needs python3 with reportlab, python-docx, openpyxl, python-pptx, pillow;
# LibreOffice; qpdf; lualatex and xelatex). The files are committed, so this is only for changing them.
set -e
cd "$(dirname "$0")/fixtures"
python3 ../make-fixtures.py
soffice --headless --convert-to pdf t.docx >/dev/null && mv t.pdf lo.pdf
soffice --headless --convert-to odt t.docx >/dev/null
soffice --headless --convert-to ods t.xlsx >/dev/null
soffice --headless --convert-to odp t.pptx >/dev/null
soffice --headless --convert-to pdf t.pptx >/dev/null && mv t.pdf lo-pptx.pdf
qpdf --object-streams=generate lo.pdf objstm.pdf
qpdf --encrypt user owner 256 -- rl.pdf enc.pdf
qpdf --stream-data=uncompress rl.pdf rl-raw.pdf
T=$(mktemp -d)
cp ../tex-sample.tex "$T/a.tex"
sed 's/\\usepackage\[T1\]{fontenc}/\\usepackage{fontspec}/' ../tex-sample.tex > "$T/b.tex"
(cd "$T" && lualatex -interaction=batchmode a.tex >/dev/null && xelatex -interaction=batchmode b.tex >/dev/null)
cp "$T/a.pdf" tex-lua.pdf
cp "$T/b.pdf" tex-xe.pdf
