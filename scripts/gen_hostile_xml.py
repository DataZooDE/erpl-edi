#!/usr/bin/env python3
"""Generate the hostile XML battery in test/data/hostile/xml (deterministic, small on disk).

    python3 scripts/gen_hostile_xml.py

Each file and the rule erpl_edi must answer with (asserted by test/sql/hostile.test):
  billion_laughs.xml   xml.doctype    nested entity expansion (would be ~3 GB)
  xxe_file.xml         xml.doctype    external entity reading /etc/hostname
  xxe_param.xml        xml.doctype    parameter entity fetching a remote DTD
  deep.xml             limit.depth    100000 nested elements inside a CII root
  malformed.xml        xml.malformed  unclosed element after a valid CII prefix
  undeclared_ns.xml    xml.namespace  element with an undeclared prefix
  utf16_invoice.xml    (reads)        a valid CII invoice in UTF-16LE with BOM
  wide_attr.xml        (reads)        CII invoice whose ID carries a 1 MiB attribute
  ns_flood.xml         limit.namespaces  CII root declaring 300 xmlns:pN prefixes (cap is 256 in scope)
  long_ns_uri.xml      (reads)        CII invoice declaring a 1 MiB namespace URI used by 10000 elements
                                      (interned once per document, so memory stays bounded)
  bad_utf8_note.xml    (reads)        valid CII invoice whose ram:Content note holds the invalid
                                      UTF-8 bytes C3 28; read with U+FFFD in place of the bad byte
  many_nodes.xml       (test only)    1 root + 1000 <a/> children = exactly 1001 nodes; core test
                                      tightens max_nodes to 1000/1001 to prove the boundary
                                      (not in the SQL battery: the default limit is 5M)
"""
import os

OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "test", "data", "hostile", "xml")
RSM = "urn:un:unece:uncefact:data:standard:CrossIndustryInvoice:100"
RAM = "urn:un:unece:uncefact:data:standard:ReusableAggregateBusinessInformationEntity:100"
UDT = "urn:un:unece:uncefact:data:standard:UnqualifiedDataType:100"

MINI = f"""<?xml version="1.0" encoding="UTF-8"?>
<rsm:CrossIndustryInvoice xmlns:rsm="{RSM}" xmlns:ram="{RAM}" xmlns:udt="{UDT}">
<rsm:ExchangedDocumentContext><ram:GuidelineSpecifiedDocumentContextParameter><ram:ID>urn:factur-x.eu:1p0:minimum</ram:ID></ram:GuidelineSpecifiedDocumentContextParameter></rsm:ExchangedDocumentContext>
<rsm:ExchangedDocument><ram:ID{{attr}}>HOSTILE-1</ram:ID><ram:TypeCode>380</ram:TypeCode><ram:IssueDateTime><udt:DateTimeString format="102">20261211</udt:DateTimeString></ram:IssueDateTime></rsm:ExchangedDocument>
<rsm:SupplyChainTradeTransaction><ram:ApplicableHeaderTradeAgreement><ram:SellerTradeParty><ram:Name>Seller</ram:Name></ram:SellerTradeParty><ram:BuyerTradeParty><ram:Name>Buyer</ram:Name></ram:BuyerTradeParty></ram:ApplicableHeaderTradeAgreement><ram:ApplicableHeaderTradeDelivery/><ram:ApplicableHeaderTradeSettlement><ram:InvoiceCurrencyCode>EUR</ram:InvoiceCurrencyCode><ram:SpecifiedTradeSettlementHeaderMonetarySummation><ram:TaxBasisTotalAmount>100.00</ram:TaxBasisTotalAmount><ram:TaxTotalAmount currencyID="EUR">19.00</ram:TaxTotalAmount><ram:GrandTotalAmount>119.00</ram:GrandTotalAmount><ram:DuePayableAmount>119.00</ram:DuePayableAmount></ram:SpecifiedTradeSettlementHeaderMonetarySummation></ram:ApplicableHeaderTradeSettlement></rsm:SupplyChainTradeTransaction>
</rsm:CrossIndustryInvoice>
"""


def write(name, data):
    mode = "wb" if isinstance(data, bytes) else "w"
    with open(os.path.join(OUT, name), mode, **({} if mode == "wb" else {"encoding": "utf-8", "newline": "\n"})) as f:
        f.write(data)


def main():
    os.makedirs(OUT, exist_ok=True)
    ents = ['<!ENTITY lol0 "lol">'] + [f'<!ENTITY lol{i} "{("&lol%d;" % (i - 1)) * 10}">' for i in range(1, 10)]
    write("billion_laughs.xml", '<?xml version="1.0"?>\n<!DOCTYPE lolz [\n' + "\n".join(ents) +
          "\n]>\n<lolz>&lol9;</lolz>\n")
    write("xxe_file.xml", '<?xml version="1.0"?>\n<!DOCTYPE r [<!ENTITY x SYSTEM "file:///etc/hostname">]>\n'
          f'<rsm:CrossIndustryInvoice xmlns:rsm="{RSM}">&x;</rsm:CrossIndustryInvoice>\n')
    write("xxe_param.xml", '<?xml version="1.0"?>\n<!DOCTYPE r [<!ENTITY % p SYSTEM "http://127.0.0.1:9/evil.dtd"> %p;]>\n'
          '<r/>\n')
    depth = 100_000
    write("deep.xml", f'<rsm:CrossIndustryInvoice xmlns:rsm="{RSM}">' + "<a>" * depth + "</a>" * depth +
          "</rsm:CrossIndustryInvoice>\n")
    write("malformed.xml", MINI.replace("{attr}", "").split("<rsm:SupplyChainTradeTransaction>")[0] +
          "<rsm:SupplyChainTradeTransaction><ram:ApplicableHeaderTradeAgreement>\n")
    write("undeclared_ns.xml", f'<rsm:CrossIndustryInvoice xmlns:rsm="{RSM}"><zz:Oops/></rsm:CrossIndustryInvoice>\n')
    write("utf16_invoice.xml", b"\xff\xfe" + MINI.replace("{attr}", "").replace('encoding="UTF-8"', 'encoding="UTF-16"')
          .encode("utf-16-le"))
    write("wide_attr.xml", MINI.replace("{attr}", ' schemeID="' + "A" * (1 << 20) + '"'))
    base = MINI.replace("{attr}", "")
    decls = "".join(f' xmlns:p{i}="urn:p{i}"' for i in range(300))
    write("ns_flood.xml", base.replace(f'xmlns:udt="{UDT}"', f'xmlns:udt="{UDT}"{decls}', 1))
    big = "urn:" + "a" * (1 << 20)
    write("long_ns_uri.xml", base.replace(f'xmlns:udt="{UDT}"', f'xmlns:udt="{UDT}" xmlns:big="{big}"', 1)
          .replace("</rsm:ExchangedDocument>", "</rsm:ExchangedDocument>" + "<big:x/>" * 10000, 1))
    note = "<ram:IncludedNote><ram:Content>bad \u00ff note</ram:Content></ram:IncludedNote>"
    data = base.replace("</ram:IssueDateTime></rsm:ExchangedDocument>", "</ram:IssueDateTime>" + note +
                        "</rsm:ExchangedDocument>", 1).encode("utf-8").replace(b"\xc3\xbf", b"\xc3\x28")
    write("bad_utf8_note.xml", data)
    write("many_nodes.xml", "<r>" + "<a/>" * 1000 + "</r>\n")


if __name__ == "__main__":
    main()
