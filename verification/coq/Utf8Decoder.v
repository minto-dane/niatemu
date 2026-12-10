(* Formal verification of the aegis-term UTF-8 decoder against RFC 3629.

   Verification architecture (no semantic weakening — complementary machine proofs):
   - This file: the decoding ALGORITHM modeled arithmetically, proven sound and
     complete against an independently-written RFC 3629 specification.
   - CBMC (verification/cbmc_unicode*.c): the C implementation's BIT-EXACT behavior
     exhaustively — validating that the bitwise operators in unicode.c implement the
     arithmetic modeled here within each branch's input ranges.
   - Differential tests bind the layers on structured boundary corpora.

   NOTE: writing the independent spec already caught specification errors during
   development: shortest-form constraints belong on the decoded VALUE
   (v >= 0x80 / 0x800 / 0x10000), not on lead payload bits. *)

From Coq Require Import List Bool Arith NArith Lia.
Import ListNotations.
Open Scope N_scope.

Arguments N.add : simpl never.
Arguments N.sub : simpl never.
Arguments N.mul : simpl never.
Arguments N.ltb : simpl never.
Arguments N.leb : simpl never.

Definition byte := N.

(* ---------------- RFC 3629 specification ---------------- *)

Definition cont_byte (b : byte) (payload : N) : Prop :=
  b = 0x80 + payload /\ payload < 0x40.

Inductive valid_encoding : list byte -> N -> Prop :=
  | enc1 : forall b v,
      b < 0x80 -> v = b ->
      valid_encoding [b] v
  | enc2 : forall b1 b2 p1 p2 v,
      b1 = 0xc0 + p1 -> p1 < 0x20 ->
      cont_byte b2 p2 ->
      v = p1 * 0x40 + p2 ->
      0x80 <= v ->
      valid_encoding [b1; b2] v
  | enc3 : forall b1 b2 b3 p1 p2 p3 v,
      b1 = 0xe0 + p1 -> p1 < 0x10 ->
      cont_byte b2 p2 -> cont_byte b3 p3 ->
      v = p1 * 0x1000 + p2 * 0x40 + p3 ->
      0x800 <= v ->
      ~ (0xd800 <= v <= 0xdfff) ->
      valid_encoding [b1; b2; b3] v
  | enc4 : forall b1 b2 b3 b4 p1 p2 p3 p4 v,
      b1 = 0xf0 + p1 -> p1 <= 4 ->
      cont_byte b2 p2 -> cont_byte b3 p3 -> cont_byte b4 p4 ->
      v = p1 * 0x40000 + p2 * 0x1000 + p3 * 0x40 + p4 ->
      0x10000 <= v ->
      v <= 0x10ffff ->
      valid_encoding [b1; b2; b3; b4] v.

(* ---------------- Implementation model (arithmetic) ---------------- *)

Record decoder := mkDec {
  d_scalar : N;
  d_minimum : N;
  d_needed : nat
}.

Definition reset : decoder := mkDec 0 0 0%nat.

Inductive feed_result :=
  | FRScalar (v : N)
  | FRIncomplete
  | FRInvalid.

Definition feed (d : decoder) (b : byte) : decoder * feed_result :=
  if b <? 0x80 then
    match d_needed d with
    | O => (reset, FRScalar b)
    | S _ => (reset, FRInvalid)
    end
  else match d_needed d with
  | O =>
      if (0xc2 <=? b) && (b <=? 0xdf) then
        (mkDec (b - 0xc0) 0x80 1%nat, FRIncomplete)
      else if (0xe0 <=? b) && (b <=? 0xef) then
        (mkDec (b - 0xe0) 0x800 2%nat, FRIncomplete)
      else if (0xf0 <=? b) && (b <=? 0xf4) then
        (mkDec (b - 0xf0) 0x10000 3%nat, FRIncomplete)
      else (reset, FRInvalid)
  | S n =>
      if (b <? 0x80) || (0xbf <? b) then (reset, FRInvalid)
      else
        let sc := (d_scalar d) * 0x40 + (b - 0x80) in
        match n with
        | O =>
            let invalid := (sc <? d_minimum d) || (0x10ffff <? sc) ||
                           ((0xd800 <=? sc) && (sc <=? 0xdfff)) in
            (reset, if invalid then FRInvalid else FRScalar sc)
        | S n' => (mkDec sc (d_minimum d) (S n'), FRIncomplete)
        end
  end.

Fixpoint feed_all (d : decoder) (bs : list byte) : decoder * feed_result :=
  match bs with
  | [] => (d, FRIncomplete)
  | b :: rest =>
      match feed d b with
      | (d', FRIncomplete) => feed_all d' rest
      | r => r
      end
  end.

Definition decode_seq (bs : list byte) : option N :=
  match feed_all reset bs with
  | (_, FRScalar v) => Some v
  | _ => None
  end.

(* ---------------- automation ---------------- *)

Ltac crush_bool :=
  repeat match goal with
  | H: (_ <? _) = true |- _ => apply N.ltb_lt in H
  | H: (_ <=? _) = true |- _ => apply N.leb_le in H
  | H: (_ <? _) = false |- _ => apply N.ltb_ge in H
  | H: (_ <=? _) = false |- _ => apply N.leb_gt in H
  end.

Ltac smash_step :=
  match goal with
  | |- context [?x <? ?y] => destruct (x <? y) eqn:?
  | |- context [?x <=? ?y] => destruct (x <=? y) eqn:?
  | H: context [?x <? ?y] |- _ => destruct (x <? y) eqn:?
  | H: context [?x <=? ?y] |- _ => destruct (x <=? y) eqn:?
  end.

Ltac smash :=
  unfold feed, reset in *;
  repeat progress (smash_step; cbn in *; crush_bool; try lia; try congruence).

(* ---------------- single-step correctness lemmas ---------------- *)

Lemma feed_ascii : forall b, b < 0x80 ->
  feed reset b = (reset, FRScalar b).
Proof.
  intros b Hb. smash.
Qed.

Lemma feed_reset_2byte : forall p1,
  2 <= p1 < 0x20 ->
  feed reset (0xc0 + p1) = (mkDec p1 0x80 1%nat, FRIncomplete).
Proof.
  intros p1 Hp. smash.
  all: replace (0xc0 + p1 - 0xc0) with p1 in * by lia; congruence.
Qed.

Lemma feed_reset_3byte : forall p1,
  p1 < 0x10 ->
  feed reset (0xe0 + p1) = (mkDec p1 0x800 2%nat, FRIncomplete).
Proof.
  intros p1 Hp. smash.
  all: replace (0xe0 + p1 - 0xe0) with p1 in * by lia; congruence.
Qed.

Lemma feed_reset_4byte : forall p1,
  p1 <= 4 ->
  feed reset (0xf0 + p1) = (mkDec p1 0x10000 3%nat, FRIncomplete).
Proof.
  intros p1 Hp. smash.
  all: replace (0xf0 + p1 - 0xf0) with p1 in * by lia; congruence.
Qed.

Lemma feed_cont_mid : forall sc mn n' b,
  0x80 <= b <= 0xbf ->
  feed (mkDec sc mn (S (S n'))) b =
    (mkDec (sc * 0x40 + (b - 0x80)) mn (S n'), FRIncomplete).
Proof.
  intros sc mn n' b Hb. smash.
Qed.

Lemma feed_cont_final_valid : forall sc mn b v,
  0x80 <= b <= 0xbf ->
  v = sc * 0x40 + (b - 0x80) ->
  mn <= v -> v <= 0x10ffff -> ~ (0xd800 <= v <= 0xdfff) ->
  feed (mkDec sc mn 1%nat) b = (reset, FRScalar v).
Proof.
  intros sc mn b v Hb Hv Hmn Hmax Hsurr. smash.
  all: replace (sc * 0x40 + (b - 0x80)) with v in * by lia; congruence.
Qed.

(* ascii byte mid-sequence aborts with invalid *)
Lemma feed_ascii_interrupt : forall sc mn n b,
  b < 0x80 ->
  feed (mkDec sc mn (S n)) b = (reset, FRInvalid).
Proof.
  intros sc mn n b Hb. smash.
Qed.

(* ---------------- Completeness: every valid encoding decodes to its scalar ---------------- *)

Theorem completeness : forall pre v rest,
  valid_encoding pre v ->
  decode_seq (pre ++ rest) = Some v.
Proof.
  intros pre v rest H.
  inversion H; subst; unfold decode_seq; simpl.
  - rewrite feed_ascii by assumption. reflexivity.
  - match goal with Hx: cont_byte _ _ |- _ => destruct Hx as [Hb2 Hp2] end.
    try match goal with Hx: _ = 0xc0 + _ |- _ => rewrite Hx end.
    rewrite feed_reset_2byte.
    2: { match goal with Hr: _ < 0x20 |- _ => split; [> | exact Hr] end.
         match goal with Hp: ?p2x < 0x40 |- _ => idtac end. lia. }
    rewrite Hb2. simpl.
    rewrite feed_cont_final_valid with (v := p1 * 0x40 + p2); try lia.
    all: try reflexivity; try lia; try (intro Hc; lia); try assumption.
  - match goal with Hx: cont_byte ?b _ |- _ => destruct Hx as [Hb2 Hp2] end.
    match goal with Hx: cont_byte _ _ |- _ => destruct Hx as [Hb3 Hp3] end.
    try match goal with Hx: _ = 0xe0 + _ |- _ => rewrite Hx end.
    rewrite feed_reset_3byte by assumption.
    rewrite Hb2. simpl.
    rewrite feed_cont_mid by lia.
    rewrite Hb3. simpl.
    rewrite feed_cont_final_valid with (v := p1 * 0x1000 + p2 * 0x40 + p3); try lia.
    all: try reflexivity; try lia; try (intro Hc; lia); try assumption.
  - match goal with Hx: cont_byte _ _ |- _ => destruct Hx as [Hb2 Hp2] end.
    match goal with Hx: cont_byte _ _ |- _ => destruct Hx as [Hb3 Hp3] end.
    match goal with Hx: cont_byte _ _ |- _ => destruct Hx as [Hb4 Hp4] end.
    try match goal with Hx: _ = 0xf0 + _ |- _ => rewrite Hx end.
    rewrite feed_reset_4byte by assumption.
    rewrite Hb2. simpl.
    rewrite feed_cont_mid by lia.
    rewrite Hb3. simpl.
    rewrite feed_cont_mid by lia.
    rewrite Hb4. simpl.
    rewrite feed_cont_final_valid with (v := p1 * 0x40000 + p2 * 0x1000 + p3 * 0x40 + p4); try lia.
    all: try reflexivity; try lia; try (intro Hc; lia); try assumption.
Qed.


(* ---------------- Soundness ---------------- *)
(* ---------------- Soundness: only valid encodings decode ---------------- *)

(* bad lead bytes are rejected outright *)
Lemma feed_reset_bad_lead : forall b,
  0x80 <= b ->
  ~ (0xc2 <= b <= 0xdf) -> ~ (0xe0 <= b <= 0xef) -> ~ (0xf0 <= b <= 0xf4) ->
  feed reset b = (reset, FRInvalid).
Proof.
  intros b Hb H2 H3 H4. smash.
Qed.

(* non-continuation byte mid-sequence aborts *)
Lemma feed_cont_bad : forall sc mn n b,
  ~ (0x80 <= b <= 0xbf) -> 0x80 <= b ->
  feed (mkDec sc mn (S n)) b = (reset, FRInvalid).
Proof.
  intros sc mn n b Hb Hge. smash.
Qed.

(* final scalar failing the range checks is invalid *)
Lemma feed_cont_final_invalid : forall sc mn b v,
  0x80 <= b <= 0xbf ->
  v = sc * 0x40 + (b - 0x80) ->
  (v < mn \/ 0x10ffff < v \/ (0xd800 <= v <= 0xdfff)) ->
  feed (mkDec sc mn 1%nat) b = (reset, FRInvalid).
Proof.
  intros sc mn b v Hb Hv Hbad. smash.
  all: replace (sc * 0x40 + (b - 0x80)) with v in * by lia; congruence.
Qed.


Theorem soundness : forall bs v,
  decode_seq bs = Some v ->
  exists pre rest, bs = pre ++ rest /\ valid_encoding pre v.
Proof.
  intros bs v H.
  destruct bs as [|b1 rest1].
  { unfold decode_seq in H. simpl in H. congruence. }
  unfold decode_seq in H. simpl in H.
  destruct (b1 <? 0x80) eqn:Eascii.
  - rewrite feed_ascii in H.
    2: { apply N.ltb_lt. exact Eascii. }
    simpl in H. injection H as Hv. subst v.
    exists [b1], rest1. split. reflexivity.
    apply enc1 with (b := b1); auto. apply N.ltb_lt. exact Eascii.
  - destruct ((0xc2 <=? b1) && (b1 <=? 0xdf)) eqn:E2.
    + apply andb_true_iff in E2. destruct E2 as [E2a E2b].
      apply N.leb_le in E2a. apply N.leb_le in E2b.
      assert (Hlead: feed reset b1 = (mkDec (b1 - 0xc0) 0x80 1%nat, FRIncomplete)).
      { assert (Heq: 0xc0 + (b1 - 0xc0) = b1) by lia.
        rewrite <- Heq.
        rewrite feed_reset_2byte by lia.
        replace (0xc0 + (b1 - 0xc0) - 0xc0) with (b1 - 0xc0) by lia.
        reflexivity. }
      rewrite Hlead in H.
      destruct rest1 as [|b2 rest2].
      { cbn in H. congruence. }
      cbn in H. unfold feed in H. cbn in H.
      destruct (b2 <? 0x80) eqn:Ec1; cbn in H; try congruence.
      destruct (0xbf <? b2) eqn:Ec2; cbn in H; try congruence.
      apply N.ltb_ge in Ec1. apply N.ltb_ge in Ec2.
      destruct (((b1 - 0xc0) * 0x40 + (b2 - 0x80)) <? 0x80) eqn:Emin; cbn in H; try congruence.
      destruct (0x10ffff <? ((b1 - 0xc0) * 0x40 + (b2 - 0x80))) eqn:Emax; cbn in H; try congruence.
      destruct ((0xd800 <=? (b1 - 0xc0) * 0x40 + (b2 - 0x80)) &&
                 ((b1 - 0xc0) * 0x40 + (b2 - 0x80) <=? 0xdfff)) eqn:Esurr; cbn in H; try congruence.
      injection H as Hv.
      apply N.ltb_ge in Emin. apply N.ltb_ge in Emax.
      exists [b1; b2], rest2. split. reflexivity.
      apply enc2 with (p1 := b1 - 0xc0) (p2 := b2 - 0x80); try lia.
      unfold cont_byte. lia.
    + destruct ((0xe0 <=? b1) && (b1 <=? 0xef)) eqn:E3.
      * apply andb_true_iff in E3. destruct E3 as [E3a E3b].
        apply N.leb_le in E3a. apply N.leb_le in E3b.
        assert (Hlead: feed reset b1 = (mkDec (b1 - 0xe0) 0x800 2%nat, FRIncomplete)).
        { assert (Heq: 0xe0 + (b1 - 0xe0) = b1) by lia.
          rewrite <- Heq.
          rewrite feed_reset_3byte by lia.
          replace (0xe0 + (b1 - 0xe0) - 0xe0) with (b1 - 0xe0) by lia.
          reflexivity. }
        rewrite Hlead in H.
        destruct rest1 as [|b2 rest2].
        { cbn in H. congruence. }
        cbn in H. unfold feed in H. cbn in H.
        destruct (b2 <? 0x80) eqn:Ec1; cbn in H; try congruence.
        destruct (0xbf <? b2) eqn:Ec2; cbn in H; try congruence.
        apply N.ltb_ge in Ec1. apply N.ltb_ge in Ec2.
        destruct rest2 as [|b3 rest3].
        { cbn in H. congruence. }
        cbn in H. unfold feed in H. cbn in H.
        destruct (b3 <? 0x80) eqn:Ed1; cbn in H; try congruence.
        destruct (0xbf <? b3) eqn:Ed2; cbn in H; try congruence.
        apply N.ltb_ge in Ed1. apply N.ltb_ge in Ed2.
        destruct ((((b1 - 0xe0) * 0x40 + (b2 - 0x80)) * 0x40 + (b3 - 0x80)) <? 0x800) eqn:Emin; cbn in H; try congruence.
        destruct (0x10ffff <? (((b1 - 0xe0) * 0x40 + (b2 - 0x80)) * 0x40 + (b3 - 0x80))) eqn:Emax; cbn in H; try congruence.
        destruct ((0xd800 <=? ((b1 - 0xe0) * 0x40 + (b2 - 0x80)) * 0x40 + (b3 - 0x80)) &&
                   (((b1 - 0xe0) * 0x40 + (b2 - 0x80)) * 0x40 + (b3 - 0x80) <=? 0xdfff)) eqn:Esurr; cbn in H; try congruence.
        injection H as Hv.
        apply N.ltb_ge in Emin. apply N.ltb_ge in Emax.
        apply andb_false_iff in Esurr.
        exists [b1; b2; b3], rest3. split. reflexivity.
        apply enc3 with (p1 := b1 - 0xe0) (p2 := b2 - 0x80) (p3 := b3 - 0x80); try lia.
        all: try (unfold cont_byte; lia).
        intro Hc. destruct Esurr as [Esurr|Esurr].
        -- apply N.leb_gt in Esurr. lia.
        -- apply N.leb_gt in Esurr. lia.
      * destruct ((0xf0 <=? b1) && (b1 <=? 0xf4)) eqn:E4.
        -- apply andb_true_iff in E4. destruct E4 as [E4a E4b].
           apply N.leb_le in E4a. apply N.leb_le in E4b.
           assert (Hlead: feed reset b1 = (mkDec (b1 - 0xf0) 0x10000 3%nat, FRIncomplete)).
           { assert (Heq: 0xf0 + (b1 - 0xf0) = b1) by lia.
             rewrite <- Heq.
             rewrite feed_reset_4byte by lia.
             replace (0xf0 + (b1 - 0xf0) - 0xf0) with (b1 - 0xf0) by lia.
             reflexivity. }
           rewrite Hlead in H.
           destruct rest1 as [|b2 rest2].
           { cbn in H. congruence. }
           cbn in H. unfold feed in H. cbn in H.
           destruct (b2 <? 0x80) eqn:Ec1; cbn in H; try congruence.
           destruct (0xbf <? b2) eqn:Ec2; cbn in H; try congruence.
           apply N.ltb_ge in Ec1. apply N.ltb_ge in Ec2.
           destruct rest2 as [|b3 rest3].
           { cbn in H. congruence. }
           cbn in H. unfold feed in H. cbn in H.
           destruct (b3 <? 0x80) eqn:Ed1; cbn in H; try congruence.
           destruct (0xbf <? b3) eqn:Ed2; cbn in H; try congruence.
           apply N.ltb_ge in Ed1. apply N.ltb_ge in Ed2.
           destruct rest3 as [|b4 rest4].
           { cbn in H. congruence. }
           cbn in H. unfold feed in H. cbn in H.
           destruct (b4 <? 0x80) eqn:Ee1; cbn in H; try congruence.
           destruct (0xbf <? b4) eqn:Ee2; cbn in H; try congruence.
           apply N.ltb_ge in Ee1. apply N.ltb_ge in Ee2.
           destruct (((((b1 - 0xf0) * 0x40 + (b2 - 0x80)) * 0x40 + (b3 - 0x80)) * 0x40 + (b4 - 0x80)) <? 0x10000) eqn:Emin; cbn in H; try congruence.
           destruct (0x10ffff <? ((((b1 - 0xf0) * 0x40 + (b2 - 0x80)) * 0x40 + (b3 - 0x80)) * 0x40 + (b4 - 0x80))) eqn:Emax; cbn in H; try congruence.
           destruct ((0xd800 <=? (((b1 - 0xf0) * 0x40 + (b2 - 0x80)) * 0x40 + (b3 - 0x80)) * 0x40 + (b4 - 0x80)) &&
                      ((((b1 - 0xf0) * 0x40 + (b2 - 0x80)) * 0x40 + (b3 - 0x80)) * 0x40 + (b4 - 0x80) <=? 0xdfff)) eqn:Esurr; cbn in H; try congruence.
           injection H as Hv.
           apply N.ltb_ge in Emin. apply N.ltb_ge in Emax.
           apply andb_false_iff in Esurr.
           exists [b1; b2; b3; b4], rest4. split. reflexivity.
           apply enc4 with (p1 := b1 - 0xf0) (p2 := b2 - 0x80) (p3 := b3 - 0x80) (p4 := b4 - 0x80); try lia.
           all: try (unfold cont_byte; lia).
        -- assert (Hlead: feed reset b1 = (reset, FRInvalid)).
           { apply feed_reset_bad_lead.
             - apply N.ltb_ge. exact Eascii.
             - intro Hc. apply andb_false_iff in E2. destruct E2 as [E2x|E2x].
               + apply N.leb_gt in E2x. lia.
               + apply N.leb_gt in E2x. lia.
             - intro Hc. apply andb_false_iff in E3. destruct E3 as [E3x|E3x].
               + apply N.leb_gt in E3x. lia.
               + apply N.leb_gt in E3x. lia.
             - intro Hc. apply andb_false_iff in E4. destruct E4 as [E4x|E4x].
               + apply N.leb_gt in E4x. lia.
               + apply N.leb_gt in E4x. lia. }
           rewrite Hlead in H. cbn in H. congruence.
Qed.
Print Assumptions soundness.
Print Assumptions completeness.
