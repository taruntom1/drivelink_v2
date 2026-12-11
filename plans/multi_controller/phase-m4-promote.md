# M4 promotion

Next: Validate the sync and open the draft sync PR into multi_controller-v13.

- [x] Prepare a merge of main into multi_controller-v13 with both branch
  histories. Keep the M4 and M6 handoffs and hardware log entries. Keep
  D-85 for M6 and use D-102 for the M4a portable errors decision.
- [ ] Compare S3 application and aux firmware inputs, generated data,
  and the bench and build paths with the pre-sync v13 branch.
  Reuse the recorded M4 passes if the inputs and test paths are equivalent
  (D-103). Repeat affected cases if equivalence cannot be shown.
- [ ] Run quick, fw-s3, fw-s3-hil-app, fw-nolog, fw-s3-package, aux-s3
  and fw-h723 locally. Record the results and outstanding bench cases.
- [ ] Open the sync PR into multi_controller-v13. A maintainer merges it
  with a merge commit to preserve main ancestry.
- [ ] Verify that the current main is an ancestor of multi_controller-v13.
  Open the promotion PR into main with ci:full. Every selected CI job
  must pass before merging.

Estimated new edits: 100–200 lines of plan and conflict resolution.
