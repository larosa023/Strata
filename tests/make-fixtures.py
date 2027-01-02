# Part of tests/make-fixtures.sh: the files made with Python libraries.
from reportlab.lib.pagesizes import letter
from reportlab.pdfgen import canvas
from reportlab.pdfbase import pdfmetrics
from reportlab.pdfbase.ttfonts import TTFont
from PIL import Image
import glob, docx, openpyxl
from pptx import Presentation
c = canvas.Canvas("rl.pdf", pagesize=letter)
c.drawString(72, 700, "Page one: introduction to the project"); c.showPage()
c.drawString(72, 700, "The Quarterly Revenue grew by 12%"); c.drawString(72, 680, "second line of page two"); c.showPage()
pdfmetrics.registerFont(TTFont('DV', glob.glob('/usr/share/fonts/**/DejaVuSans.ttf', recursive=True)[0])); c.setFont('DV', 12)
c.drawString(72, 700, "Café déjà vu — concrete pour schedule"); c.showPage(); c.save()
d = docx.Document(); d.add_paragraph("First page talks about foundations.")
d.add_page_break(); d.add_paragraph("Second page: structural steel takeoff & rebar.")
d.add_page_break(); d.add_paragraph("Third page mentions the drywall allowance."); d.save("t.docx")
wb = openpyxl.Workbook(); ws = wb.active; ws.title = "Budget"; ws["A1"] = "Item"; ws["B1"] = "Cost"
for r in range(2, 20): ws.cell(r, 1, f"line {r}"); ws.cell(r, 2, r * 10)
ws["A14"] = "Elevator shaft framing"; wb.create_sheet("Notes")["C5"] = "call the elevator sub"; wb.save("t.xlsx")
p = Presentation()
for i, txt in enumerate(["Kickoff meeting", "Schedule and milestones", "Budget overrun risks"]):
    s = p.slides.add_slide(p.slide_layouts[1]); s.shapes.title.text = txt; s.placeholders[1].text = f"body text {i}"
p.slides[1].notes_slide.notes_text_frame.text = "remember the crane permit"; p.save("t.pptx")
open("t.txt", "w").write("alpha\nbeta gamma\n\nthe needle is here\nend\n")
ex = Image.Exif(); ex[0x0112] = 6   # EXIF: turn 90 degrees to show it upright
Image.linear_gradient("L").resize((4000, 3000)).convert("RGB").save("photo-rotated.jpg", quality=40, exif=ex.tobytes())
Image.linear_gradient("L").resize((800, 600)).convert("RGBA").save("graphic.png")
