'use strict';

const BpmnEditorConversations = (() => {
  const { MODEL, XSI, attribute, child, children, create, resolve, resolveImported, reindex } = BpmnEditorDocument;
  const { conversationMembers, addRootDeclaration, makeId } = BpmnEditorAuthoring;
  const XPath = 'http://www.w3.org/1999/XPath';

  function called(document, files, node) {
    return resolveImported(document, files, node, attribute(node, 'calledCollaborationRef'));
  }

  function participantChoices(document, files, node) {
    const target = called(document, files, node);
    return {
      inner: children(target, MODEL, 'participant'),
      outer: conversationMembers(document, node, 'participantRef')
    };
  }

  function reference(destination, target, originalScope = destination) {
    const id = attribute(target, 'id');
    if (destination.ownerDocument === target.ownerDocument) return id;
    const ns = attribute(target.ownerDocument.documentElement, 'targetNamespace');
    const prefix = destination.lookupPrefix(ns) || originalScope.lookupPrefix(ns);
    if (!prefix) throw new Error(`The bundle needs a namespace prefix for ${ns}.`);
    if (destination.lookupNamespaceURI(prefix) !== ns)
      destination.setAttributeNS('http://www.w3.org/2000/xmlns/', `xmlns:${prefix}`, ns);
    return `${prefix}:${id}`;
  }

  function participantPairs(document, files, node) {
    return children(node, MODEL, 'participantAssociation').map(association => {
      const inner = child(association, MODEL, 'innerParticipantRef');
      const outer = child(association, MODEL, 'outerParticipantRef');
      return {
        association,
        inner: inner && resolveImported(document, files, inner, inner.textContent),
        outer: outer && resolveImported(document, files, outer, outer.textContent)
      };
    });
  }

  function label(node) {
    return attribute(node, 'name') || attribute(node, 'id');
  }

  function linkLabel(document, files, link) {
    const source = resolve(document, link, attribute(link, 'sourceRef'));
    const target = resolve(document, link, attribute(link, 'targetRef'));
    const [call, participant] = source?.localName === 'callConversation' ? [source, target] : [target, source];
    if (call?.localName !== 'callConversation' || participant?.localName !== 'participant') return '';
    const association = participantPairs(document, files, call).find(pair => pair.outer === participant);
    return association?.inner ? label(association.inner) : '';
  }

  function addParticipantPair(document, files, node, innerId, outerId) {
    const choices = participantChoices(document, files, node);
    const inner = choices.inner.find(party => attribute(party, 'id') === innerId);
    const outer = choices.outer.find(party => attribute(party, 'id') === outerId);
    if (!inner || !outer) throw new Error('Select one called participant and one participant linked to this call conversation.');
    if (participantPairs(document, files, node).some(pair => pair.inner === inner && pair.outer === outer))
      throw new Error('This participant mapping already exists.');
    const association = create(node, MODEL, 'bpmn', 'participantAssociation');
    association.setAttribute('id', makeId(document, 'participantAssociation'));
    for (const [key, party] of [['innerParticipantRef', inner], ['outerParticipantRef', outer]]) {
      const ref = association.appendChild(create(association, MODEL, 'bpmn', key));
      ref.textContent = reference(ref, party, node);
    }
    node.appendChild(association);
    document.changed = true;
    reindex(document);
  }

  function correlationKeys(node) {
    return children(node, MODEL, 'correlationKey');
  }

  function correlationMessages(document, files, node) {
    const output = new Set();
    for (const flow of conversationMembers(document, node, 'messageFlowRef')) {
      const message = resolveImported(document, files, flow, attribute(flow, 'messageRef'));
      if (message?.localName === 'message') output.add(message);
      else throw new Error('Set a named message on each grouped message flow before adding a correlation key.');
    }
    if (!output.size) throw new Error('Group at least one named message flow before adding a correlation key.');
    return Array.from(output);
  }

  function addCorrelation(document, files, node, name, expression) {
    if (!name.trim() || !expression.trim()) throw new Error('Enter a correlation key name and an XPath expression.');
    const messages = correlationMessages(document, files, node);
    const root = document.xml.documentElement;
    for (const message of messages) {
      if (message.ownerDocument !== document.xml && !root.lookupPrefix(attribute(message.ownerDocument.documentElement, 'targetNamespace')))
        throw new Error('Declare the imported message namespace prefix on the BPMN definitions.');
    }
    const property = addRootDeclaration(document, 'correlationProperty', { name: name.trim() });
    const propertyId = attribute(property, 'id');
    for (const message of messages) {
      const retrieval = property.appendChild(create(property, MODEL, 'bpmn', 'correlationPropertyRetrievalExpression'));
      retrieval.setAttribute('messageRef', reference(retrieval, message));
      const path = retrieval.appendChild(create(retrieval, MODEL, 'bpmn', 'messagePath'));
      path.setAttribute('language', XPath);
      path.textContent = expression;
    }
    const key = create(node, MODEL, 'bpmn', 'correlationKey');
    key.setAttribute('id', makeId(document, 'correlationKey'));
    key.setAttribute('name', name.trim());
    key.appendChild(create(key, MODEL, 'bpmn', 'correlationPropertyRef')).textContent = propertyId;
    const before = Array.from(node.children).find(child =>
      BpmnEditorAuthoring.isConversation(child) || child.namespaceURI === MODEL && child.localName === 'participantAssociation');
    node.insertBefore(key, before ?? null);
    document.changed = true;
    reindex(document);
  }

  function removeCorrelation(document, key) {
    const used = Array.from(document.index.values()).some(node => node?.localName === 'correlationSubscription' &&
      resolve(document, node, attribute(node, 'correlationKeyRef')) === key);
    if (used) throw new Error('A process correlation subscription still uses this key.');
    key.remove();
    document.changed = true;
    reindex(document);
  }

  function removeParticipantPair(document, association) {
    association.remove();
    document.changed = true;
    reindex(document);
  }

  return { called, label, linkLabel, participantChoices, participantPairs, addParticipantPair, removeParticipantPair,
    correlationKeys, addCorrelation, removeCorrelation };
})();
