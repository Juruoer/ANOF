CREATE INDEX identity_subject ON identity_audit_events(subject_user_id,occurred_at,sequence) WHERE subject_user_id IS NOT NULL;
CREATE INDEX deletion_subject ON deletion_audit_events(user_id,occurred_at,sequence);
CREATE INDEX policy_subject ON transfer_policy_audit_events(user_id,occurred_at,sequence) WHERE user_id IS NOT NULL;
CREATE INDEX budget_activity ON transfer_audit_events(occurred_at,sequence) WHERE kind=6;
CREATE INDEX nodes_trash_edges ON nodes(trash_entry_id,parent_id,id) WHERE trash_entry_id IS NOT NULL;
