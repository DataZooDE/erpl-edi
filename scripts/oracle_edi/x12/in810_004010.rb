# The 004010 810 Invoice for the oracle: stupidedi's own IN810 lacks NTE, CUR, PER, DTM, line SAC and the N1 loop's
# REF/PER, which erpl_edi writes. This definition follows the published 004010 810 segment table (positions, loops,
# requirements and repeats as listed at https://www.stedi.com/edi/x12-004010/810, fetched 2026-12-16), restricted to the
# segments stupidedi has definitions for. Segments outside it make the parse fail ("cannot occur here").
module Stupidedi
  module TransactionSets
    module FortyTen
      module Standards
        b = Builder
        d = Schema
        r = SegmentReqs
        s = SegmentDefs

        IN810_FULL = b.build("IN", "810", "Invoice",
          d::TableDef.header("1 - Header",
            s::ST.use(10, r::Mandatory, d::RepeatCount.bounded(1)),
            s::BIG.use(20, r::Mandatory, d::RepeatCount.bounded(1)),
            s::NTE.use(30, r::Optional, d::RepeatCount.bounded(100)),
            s::CUR.use(40, r::Optional, d::RepeatCount.bounded(1)),
            s::REF.use(50, r::Optional, d::RepeatCount.bounded(12)),
            s::PER.use(60, r::Optional, d::RepeatCount.bounded(3)),
            d::LoopDef.build("N1", d::RepeatCount.bounded(200),
              s::N1.use(70, r::Mandatory, d::RepeatCount.bounded(1)),
              s::N2.use(80, r::Optional, d::RepeatCount.bounded(2)),
              s::N3.use(90, r::Optional, d::RepeatCount.bounded(2)),
              s::N4.use(100, r::Optional, d::RepeatCount.bounded(1)),
              s::REF.use(110, r::Optional, d::RepeatCount.bounded(12)),
              s::PER.use(120, r::Optional, d::RepeatCount.bounded(3))),
            s::ITD.use(130, r::Optional, d::RepeatCount.unbounded),
            s::DTM.use(140, r::Optional, d::RepeatCount.bounded(10)),
            s::PID.use(160, r::Optional, d::RepeatCount.bounded(200))),
          d::TableDef.detail("2 - Detail",
            d::LoopDef.build("IT1", d::RepeatCount.bounded(200000),
              s::IT1.use(10, r::Mandatory, d::RepeatCount.bounded(1)),
              s::QTY.use(15, r::Optional, d::RepeatCount.bounded(5)),
              s::CUR.use(20, r::Optional, d::RepeatCount.bounded(1)),
              s::TXI.use(40, r::Optional, d::RepeatCount.bounded(10)),
              s::CTP.use(50, r::Optional, d::RepeatCount.bounded(25)),
              d::LoopDef.build("PID", d::RepeatCount.bounded(1000),
                s::PID.use(60, r::Mandatory, d::RepeatCount.bounded(1))),
              s::ITD.use(110, r::Optional, d::RepeatCount.bounded(2)),
              s::REF.use(120, r::Optional, d::RepeatCount.bounded(12)),
              s::PER.use(140, r::Optional, d::RepeatCount.bounded(5)),
              s::DTM.use(150, r::Optional, d::RepeatCount.bounded(10)),
              d::LoopDef.build("SAC", d::RepeatCount.bounded(25),
                s::SAC.use(180, r::Mandatory, d::RepeatCount.bounded(1)),
                s::TXI.use(190, r::Optional, d::RepeatCount.bounded(10))))),
          d::TableDef.summary("3 - Summary",
            s::TDS.use(10, r::Mandatory, d::RepeatCount.bounded(1)),
            s::TXI.use(20, r::Optional, d::RepeatCount.bounded(10)),
            d::LoopDef.build("SAC", d::RepeatCount.bounded(25),
              s::SAC.use(40, r::Mandatory, d::RepeatCount.bounded(1)),
              s::TXI.use(50, r::Optional, d::RepeatCount.bounded(10))),
            s::CTT.use(70, r::Optional, d::RepeatCount.bounded(1)),
            s::SE.use(80, r::Mandatory, d::RepeatCount.bounded(1))))
      end
    end
  end
end
